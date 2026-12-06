/* radar-server: tests (node test.mjs), with a real radar picture (made by the board's mirror_json.c) as the pattern. */
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { openDb, prune, KEEP_POSITIONS_DAYS } from './db.mjs';
import { makeServer } from './server.mjs';
const base = JSON.parse(readFileSync(process.argv[2] || new URL('./fixtures/egbb-picture.json', import.meta.url), 'utf8'));
const db = openDb(':memory:'), token = 'test-token-123';
const srv = makeServer({ db, token, page: 'page', log: () => {} }).listen(0);
await new Promise(r => srv.on('listening', r));
const url = `http://127.0.0.1:${srv.address().port}`;
const post = (body, tok = token) => fetch(url + '/api/ingest', { method: 'POST', headers: { Authorization: 'Bearer ' + tok }, body: typeof body === 'string' ? body : JSON.stringify(body) });
const get = p => fetch(url + p).then(r => r.json());
let checks = 0; const ok = (c, m) => { assert.ok(c, m); checks++; };
const D2R = Math.PI / 180;
/* A day at EGBB: a picture every 10 s from 06:00 to 22:00 UTC, except a gap 12:00-12:10 (the radar was off). */
const day0 = Date.UTC(2026, 11, 5) / 1000;
const pic = (t) => { const p = JSON.parse(JSON.stringify(base)); p.now = t; p.fix_age = 2500;
  p.ac.forEach((a, i) => { const s = (t - day0) % 3600; const nm = a.gs * s / 3600 % 40; a.lat = base.ac[i].lat + nm * Math.cos(a.trk * D2R) / 60 * 0.1; });
  return p; };
let sent = 0;
for (let t = day0 + 6 * 3600; t < day0 + 22 * 3600; t += 10) {
  if (t >= day0 + 12 * 3600 && t < day0 + 12 * 3600 + 600) continue;
  const p = pic(t); p.log = [];
  if ((t - day0) % 3600 === 0) p.log = [{ t: t - 5, arr: true, inf: false, cs: 'EZY12AB', tail: 'G-EZAA', type: 'A319', other: 'LEMG', field: 'EGBB' },
                                        { t: t - 300, arr: false, inf: true, cs: 'RYR8K', tail: 'EI-DCL', type: 'B738', other: 'LEPA', field: 'EGBB' }];
  if (sent === 5) p.ac.push({ ...p.ac[0], hex: 'abcdef', cs: 'SECRET1', reg: '', blk: true });   /* privacy-blocked: never stored */
  const r = await post(p); if (r.status !== 200) throw new Error('ingest ' + r.status + ' ' + await r.text()); sent++;
}
ok(sent === 16 * 360 - 60, 'sent pictures'); console.log(`ingested ${sent} pictures (one day, 10 s apart, with a 10-minute gap)`);
/* refusals */
ok((await post(pic(day0 + 30000), 'wrong')).status === 401, 'wrong token refused');
ok((await fetch(url + '/api/ingest', { method: 'POST', body: '{}' })).status === 401, 'no token refused');
ok((await post('not json')).status === 400, 'not JSON');
ok((await post({ ...pic(day0 + 30000), fix_age: -1 })).status === 422, 'demo traffic not stored');
ok((await post({ ...pic(day0 + 30000), now: 0 })).status === 422, "clock not set: not stored");
ok((await post({ ...pic(day0 + 30000), v: 2 })).status === 422, 'unknown version');
ok((await fetch(url + '/api/sites', { method: 'DELETE' })).status === 405, 'read-only');
const big = JSON.stringify({ ...pic(day0 + 30000), junk: 'x'.repeat(300000) });
ok(await post(big).then(r => r.status).catch(() => 'reset') !== 200, 'oversized refused');
/* sites, timeline, gap, frame */
const sites = await get('/api/sites'); ok(sites.length === 1 && sites[0].code === 'EGBB' && sites[0].name.includes('Birmingham'), 'site');
const tl = await get(`/api/timeline?site=EGBB&from=${day0}&to=${day0 + 86400}`); ok(tl.length === sent, 'timeline complete');
const f = await get(`/api/frame?site=EGBB&t=${day0 + 9 * 3600 + 5}`);
ok(!f.gap && f.ac.length === base.ac.length && f.snap_t === day0 + 9 * 3600, 'frame: the last picture at or before t');
ok(f.fix_age === Math.round((5 + 2.5) * 1000), 'fix_age moves on with t (for dead reckoning)');
ok(f.centre.rwy.length === base.centre.rwy.length, 'runways kept');
ok(!f.ac.some(a => a.hex === 'abcdef'), 'blocked aircraft not in any picture');
const g = await get(`/api/frame?site=EGBB&t=${day0 + 12 * 3600 + 300}`);
ok(g.gap && g.last === day0 + 12 * 3600 - 10 && g.next === day0 + 12 * 3600 + 600, 'the gap is a gap, with its edges');
ok((await get(`/api/frame?site=EGBB&t=${day0 + 3 * 3600}`)).gap, 'before the first picture: gap');
ok((await get('/api/frame?site=ZZZZ&t=1')).error, 'unknown site');
const rf = f.ac.find(a => a.from); ok(!rf || rf.rfit, 'a route only where it fits');
/* events: once each, though sent in many pictures; "~" kept */
const ev = await get('/api/events?field=EGBB'); ok(ev.length === 2 * 15, 'each event once (30: 2 an hour, 06-21h, but not 12h: the gap)');
ok(ev.filter(e => e.inf).length === 15 && ev.every(e => e.inf === (e.cs === 'RYR8K')), '"~" inferred kept');
ok((await get('/api/events?q=ezy')).every(e => e.cs === 'EZY12AB') && (await get('/api/events?q=lepa')).length === 15, 'search: callsign, other airport');
ok((await get('/api/events?q=%25')).length === 0 && (await get('/api/events?q=_')).length === 0, 'search: % and _ are letters, not wildcards');
ok((await get(`/api/events?q=&from=${day0 + 20 * 3600}`)).length === 2, 'search: from (only the 21:00 pair; the 20:00 pair is stamped just before 20:00)');
/* one aircraft */
const ac = await get('/api/aircraft?q=EZY12AB'); ok(ac.length === 1 && ac[0].regs.includes('G-EZAA') && ac[0].events.length === 15 && ac[0].airlines.includes('easyJet'), 'aircraft by callsign');
ok((await get('/api/aircraft?q=' + ac[0].hex))[0].hex === ac[0].hex, 'aircraft by hex');
ok((await get('/api/aircraft?q=SECRET1')).length === 0, 'blocked aircraft: no history at all');
const only = await get('/api/aircraft?q=ryr8k'); ok(only.length === 1 && only[0].hex === null && only[0].events.length === 15 && only[0].events.every(e => e.inf), 'in the log only: its movements, no pictures');
const tr = await get(`/api/track?hex=${ac[0].hex}&from=${day0}&to=${day0 + 86400}`); ok(tr.length === sent, 'track');
/* stats, in the viewer's time zone */
const st2 = await get(`/api/stats?field=EGBB&days=365&off=60`);
ok(st2.coverage.length === 1 && st2.coverage[0].pictures === sent, 'coverage: pictures per day');
ok(st2.total.arr === 15 && st2.total.dep === 15 && st2.total.inferred === 15, 'stats totals');
ok(st2.perHour.find(h => h.hour === 7).arr === 1, 'stats per hour, local (UTC+1): the 06:00Z arrival is 07:00 local');
ok(st2.airlines[0].code === 'EZY' || st2.airlines[0].code === 'RYR', 'airlines');
ok(st2.airlines.find(a => a.code === 'EZY').name === 'easyJet', 'airline names from the pictures');
/* 90 days on: positions go, events stay */
const r = prune(db, day0 + (KEEP_POSITIONS_DAYS + 1) * 86400);
ok(r.snaps === sent, 'pruned all pictures after 90 days');
ok((await get('/api/events?field=EGBB')).length === 30, 'events kept forever');
ok((await get(`/api/frame?site=EGBB&t=${day0 + 9 * 3600}`)).gap, 'replay after pruning: no data (honest)');
srv.close();
console.log(`${checks} checks passed`);
