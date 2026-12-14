#!/usr/bin/env node
/*
 * ESP32 Plane Radar · movements prototype (tickets 15, 18 and 21: GJA-1022, GJA-1025, GJA-1028).
 *
 * ADS-B has no "landed" or "took off" messages, so we infer them. This
 * replays saved adsb.fi polls through the SAME state machine as the board's
 * movements.c and prints what the Movements board would show.
 *
 *   node movements.mjs fixtures/movements-synthetic.json --trace   made-up scenarios, no network
 *   node adsb.mjs EGBB 50 --save          record your own (Ctrl+C after 30-60 minutes)
 *   node movements.mjs captures            then: replay everything in captures/
 *   node movements.mjs captures --routes   ... also look up routes (hexdb.io, cached)
 *   node movements.mjs captures --trace    ... and print every state change
 *
 * The rules (spec part 5.5) are listed in movements.c; the numbers are below.
 * "Lost" = no NEW position for 30 s: adsb.fi repeats the last position (with
 * seen_pos counting up) for about a minute after losing an aircraft.
 */
import { pathToFileURL } from 'node:url';
import { existsSync, readdirSync, readFileSync, writeFileSync, mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { callsignOk, parseRoute, fits } from './routes.mjs';

/* EGBB from the UK AIP (AD 2.2, AIRAC 26 Nov 2026): elevation 339 ft. */
export const EGBB = { icao: 'EGBB', lat: 52.453899, lon: -1.748030, elev: 339 };
const C = { ARRIVING_NM: 50, ARRIVING_MIN: 30, LIKELY_NM: 15, LIKELY_AGL: 6000, LIKELY_DEG: 30, LIKELY_POLLS: 2,
            LIKELY_GONE_NM: 20, DEPART_GONE_NM: 25, DEPARTING_MAX: 3, GROUND_NM: 3, LOST_NM: 2, LOST_AGL: 500, LOST_S: 30, DEP_FIRST_AGL: 2000,
            DEP_FIRST_NM: 5, CLIMB_FPM: 300, FORGET_S: 600, SHOW_S: 60, TRACK_MAX: 128, SAME_EVENT_S: 600 };
const D2R = Math.PI / 180, PIA = 4, LADD = 8;

/* ---------- movements.c, line for line ---------- */
export function makeBoard(field) {
  let tracks = new Map(), log = [];
  const slots = new Array(C.TRACK_MAX).fill(null);              /* ticket 21: the board's table, slot for slot */
  const flat = (lat, lon) => { const e = (lon - field.lon) * 60 * Math.cos(field.lat * D2R), n = (lat - field.lat) * 60;
    let b = Math.atan2(e, n) / D2R; if (b < 0) b += 360; return { dist: Math.fround(Math.hypot(e, n)), brg: b }; };
  const between = (a, b) => { const d = Math.abs(a - b) % 360; return d > 180 ? 360 - d : d; };
  /* ticket 21: the same flight, same kind of event, same field, within 10 minutes, nothing in between: once */
  const already = (t, arrival, when) => { const e = log.find(e => e.callsign === t.callsign && e.field === field.icao);
    return !!e && e.arrival === arrival && Math.abs(when - e.when) < C.SAME_EVENT_S; };
  const event = (t, arrival, inferred, when) => {
    if (already(t, arrival, when)) return;
    log.unshift({ when, arrival, inferred, callsign: t.callsign, tail: t.tail, type: t.type, other: (arrival ? t.from : t.to) || '', field: field.icao });
    log = log.slice(0, 8);
  };
  /* ticket 21: find(): full table: the longest unseen goes, never one updated in this poll; else the
     farthest doing nothing, if farther than the newcomer; else the newcomer waits */
  function create(hex, fix, poll, dist) {
    let free = -1, oldest = -1, far = -1;
    for (let i = 0; i < C.TRACK_MAX; i++) {
      const t = slots[i];
      if (!t) { if (free < 0) free = i; continue; }
      if (t.polled !== poll) { if (oldest < 0 || t.seen < slots[oldest].seen) oldest = i; }
      else if (t.state === 'NONE' && t.dist > dist && (far < 0 || t.dist > slots[far].dist)) far = i;
    }
    const i = free >= 0 ? free : oldest >= 0 ? oldest : far;
    if (i < 0) return null;
    if (slots[i]) tracks.delete(slots[i].hex);
    const t = { hex, state: 'NONE', atField: false, wasAirborne: false, descending: false, likely: 0, dist: 0, agl: 0, gs: 0, seen: fix, polled: 0 };
    slots[i] = t; tracks.set(hex, t); return t;
  }
  function update(list, now) {
    for (const a of list) { const t = tracks.get(a.hex); if (t) t.polled = now; }   /* ticket 21: everyone in this poll first */
    for (const a of list) {
      const fix = now - Math.round(Math.fround(a.age));          /* when this position was new */
      const { dist, brg } = flat(a.lat, a.lon);
      const hereTo = a.to === field.icao, hereFrom = a.from === field.icao;
      const isNew = !tracks.has(a.hex);
      if (isNew && dist > C.LIKELY_GONE_NM && !hereTo && !hereFrom) continue;   /* ticket 21: can't matter here */
      const t = isNew ? create(a.hex, fix, now, dist) : tracks.get(a.hex);
      if (!t) continue;                                           /* table full this poll */
      t.polled = now;
      if (!isNew && fix <= t.seen) continue;                      /* the same old position again */
      const agl = a.ground ? 0 : a.alt - field.elev;
      const descending = !a.ground && (a.vrate < -C.CLIMB_FPM || (!isNew && t.agl - agl >= 100));
      const climbing = !a.ground && (a.vrate > C.CLIMB_FPM || (!isNew && agl - t.agl >= 100));
      const closing = !isNew && dist < t.dist;
      const toField = (brg + 180) % 360;
      Object.assign(t, { callsign: a.callsign, tail: a.blocked ? 'Blocked' : a.reg, type: a.type, from: a.from || '', to: a.to || '' });
      if (isNew && !a.ground && agl < C.DEP_FIRST_AGL && dist <= C.DEP_FIRST_NM && hereFrom) { t.state = 'DEPARTED'; t.departed = now; event(t, false, false, now); }
      else if (t.atField && !a.ground && climbing && dist <= C.GROUND_NM && t.state !== 'DEPARTED') { t.state = 'DEPARTED'; t.atField = false; t.departed = now; event(t, false, false, now); }
      if (a.ground && dist <= C.GROUND_NM) {
        if (t.state === 'ARRIVING' || t.state === 'LIKELY' || (t.wasAirborne && t.state !== 'LANDED' && t.state !== 'DEPARTED')) { t.state = 'LANDED'; event(t, true, false, now); }
        else if (t.state === 'DEPARTED') t.state = 'NONE';
        t.atField = true;
      } else if (!a.ground && t.state !== 'LANDED' && t.state !== 'DEPARTED') {
        const likelyNow = dist <= C.LIKELY_NM && descending && agl < C.LIKELY_AGL && between(a.track, toField) <= C.LIKELY_DEG;
        if (t.state !== 'LIKELY') t.likely = likelyNow ? t.likely + 1 : 0;
        if (t.state === 'LIKELY' && dist > C.LIKELY_GONE_NM) { t.state = 'NONE'; t.likely = 0; }
        else if (t.state !== 'LIKELY' && t.likely >= C.LIKELY_POLLS) t.state = 'LIKELY';
        else if (t.state !== 'LIKELY') {
          const eta = a.gs ? dist / a.gs * 60 : 1e9;
          t.state = hereTo && (closing || t.state === 'ARRIVING') && (dist <= C.ARRIVING_NM || eta <= C.ARRIVING_MIN) ? 'ARRIVING' : 'NONE';
        }
      } else if (!a.ground && ((t.state === 'LANDED' && dist > C.LIKELY_GONE_NM) || (t.state === 'DEPARTED' && dist > C.DEPART_GONE_NM))) t.state = 'NONE';
      if (!a.ground) t.wasAirborne = true;
      Object.assign(t, { descending, dist, agl, gs: a.gs, alt: a.alt, seen: fix });
    }
    for (let i = 0; i < C.TRACK_MAX; i++) {                    /* slot order, as movements.c */
      const t = slots[i]; if (!t) continue;
      if ((t.state === 'ARRIVING' || t.state === 'LIKELY') && now - t.seen >= C.LOST_S && t.dist <= C.LOST_NM && t.agl < C.LOST_AGL && t.descending) {
        t.state = 'LANDED'; event(t, true, true, t.seen);
      }
      if (now - t.seen > C.FORGET_S) { tracks.delete(t.hex); slots[i] = null; }
    }
  }
  function arriving() {
    const newest = Math.max(0, ...[...tracks.values()].map(t => t.seen));
    return [...tracks.values()].filter(t => (t.state === 'ARRIVING' || t.state === 'LIKELY') && newest - t.seen <= C.SHOW_S)
      .sort((a, b) => a.dist - b.dist).slice(0, 8)
      .map(t => ({ hex: t.hex, callsign: t.callsign, likely: t.state === 'LIKELY', dist: t.dist, eta: t.gs ? Math.round(t.dist / t.gs * 60) : -1, from: t.from }));
  }
  /* Ticket 18: departed, still within 25 nm, newest first, at most 3. */
  function departing() {
    const newest = Math.max(0, ...[...tracks.values()].map(t => t.seen));
    return [...tracks.values()].filter(t => t.state === 'DEPARTED' && newest - t.seen <= C.SHOW_S && t.dist <= C.DEPART_GONE_NM)
      .sort((a, b) => b.departed - a.departed).slice(0, C.DEPARTING_MAX)
      .map(t => ({ hex: t.hex, callsign: t.callsign, to: t.to, dist: t.dist, alt: t.alt }));
  }
  return { update, events: () => log, arriving, departing, stateOf: hex => tracks.get(hex)?.state ?? 'NONE', tracks };
}

/* One adsb.fi record -> what the state machine needs (like adsb_parse.c). */
export function toInput(a, routeOf) {
  if (typeof a.lat !== 'number' || typeof a.lon !== 'number') return null;
  const ground = a.alt_baro === 'ground', blocked = ((a.dbFlags ?? 0) & (PIA | LADD)) !== 0;
  const flight = (a.flight ?? '').trim();
  const callsign = blocked ? (flight && flight !== a.r ? flight : 'Blocked') : (flight || a.r || a.hex);
  const r = !blocked && routeOf ? routeOf(callsign) : null;
  const ok = r && fits(r, a.lat, a.lon);
  return { hex: a.hex, callsign, reg: a.r ?? '', type: a.desc || a.t || '', lat: a.lat, lon: a.lon,
           alt: ground ? 0 : Math.trunc(typeof a.alt_baro === 'number' ? a.alt_baro : (a.alt_geom ?? 0)), ground,
           gs: Math.trunc((a.gs ?? 0) + 0.5), track: Math.trunc((a.track ?? 0) + 0.5) % 360,
           vrate: Math.trunc(a.baro_rate ?? a.geom_rate ?? 0), blocked, age: a.seen_pos ?? 0,
           from: ok ? r.from.icao : null, to: ok ? r.to.icao : null };
}

const hhmm = (s, tz) => new Date(s * 1000).toLocaleTimeString('en-GB', { hour: '2-digit', minute: '2-digit', timeZone: tz });

async function main() {
  const args = process.argv.slice(2);
  const dir = args.find(a => !a.startsWith('--')) ?? 'captures';
  let polls, fixtureRoutes = null;
  if (dir.endsWith('.json')) {                       /* a fixture: { routes, polls } in one file */
    const fx = JSON.parse(readFileSync(dir, 'utf8'));
    polls = fx.polls; fixtureRoutes = fx.routes;
  } else {
    if (!existsSync(dir)) { console.log(`No ${dir}/ folder. Record first: node adsb.mjs EGBB 50 --save`); return; }
    polls = readdirSync(dir).filter(f => f.endsWith('.json') && f !== 'routes-cache.json')
      .map(f => JSON.parse(readFileSync(join(dir, f), 'utf8'))).filter(p => Array.isArray(p.ac));
  }
  polls.sort((a, b) => a.now - b.now);
  if (!polls.length) { console.log(`No saved polls in ${dir}. Record first: node adsb.mjs EGBB 50 --save`); return; }
  /* Routes: from the fixture, or the routes.mjs cache, and (with --routes) looked up, politely. */
  const CACHE = 'captures/routes-cache.json';
  const cache = fixtureRoutes ?? (existsSync(CACHE) ? JSON.parse(readFileSync(CACHE, 'utf8')) : {});
  if (args.includes('--routes')) {
    const want = [...new Set(polls.flatMap(p => p.ac.map(a => (a.flight ?? '').trim())).filter(c => callsignOk(c) && !(c in cache)))];
    console.log(`Looking up ${want.length} routes on hexdb.io, one a second...`);
    for (const cs of want) {
      const res = await fetch('https://hexdb.io/api/v2/routes/' + cs, { headers: { 'User-Agent': 'esp32-plane-radar-prototype/1.0' } });
      if (res.status === 200) cache[cs] = parseRoute(await res.json()) ?? { found: false };
      else if (res.status === 404) cache[cs] = { found: false };
      await new Promise(r => setTimeout(r, 1000));
    }
    mkdirSync('captures', { recursive: true }); writeFileSync(CACHE, JSON.stringify(cache, null, 1));
  }
  const board = makeBoard(EGBB), trace = args.includes('--trace'), before = new Map();
  for (const p of polls) {
    const now = Math.round(p.now / 1000);
    const list = p.ac.map(a => toInput(a, cs => cache[cs] ?? null)).filter(Boolean);
    board.update(list, now);
    if (process.env.EACH) console.log('@' + now + ' ' + board.departing().map(d => d.hex + ':' + d.dist.toFixed(1)).join(' '));
    if (trace) for (const [hex, t] of board.tracks) {
      if (before.get(hex) !== t.state) { console.log(`${hhmm(now, 'UTC')}Z  ${t.callsign.padEnd(8)} ${before.get(hex) ?? '(new)'} -> ${t.state}  ${t.dist.toFixed(1)} nm, ${t.agl} ft above the field`); before.set(hex, t.state); }
    }
  }
  const first = Math.round(polls[0].now / 1000), last = Math.round(polls.at(-1).now / 1000);
  console.log(`\n${polls.length} polls, ${hhmm(first, 'UTC')}Z to ${hhmm(last, 'UTC')}Z, around ${EGBB.icao} (elevation ${EGBB.elev} ft)\n`);
  console.log('ARRIVING (at the end of the recording)');
  const arr = board.arriving();
  if (!arr.length) console.log('  (none)');
  for (const a of arr) console.log(`  ${a.callsign.padEnd(8)} ${(a.likely ? 'Likely arrival' : 'from ' + a.from).padEnd(15)} ${a.dist.toFixed(1).padStart(5)} nm  ~${a.eta} min`);
  console.log('\nDEPARTING (at most 3, until 25 nm)');
  const dep = board.departing();
  if (!dep.length) console.log('  (none)');
  for (const d of dep) console.log(`  ${d.callsign.padEnd(8)} ${(d.to ? 'to ' + d.to : '').padEnd(15)} ${d.dist.toFixed(1).padStart(5)} nm`);
  console.log('\nMOVEMENTS (last 8, newest first)');
  if (!board.events().length) console.log('  (none)');
  for (const e of board.events()) console.log(`  ${hhmm(e.when, 'UTC')}Z ${hhmm(e.when, 'Europe/London')}  ${e.arrival ? 'ARR' : 'DEP'}${e.inferred ? '~' : ' '} ${e.callsign.padEnd(8)} ${e.tail.padEnd(9)} ${e.type.slice(0, 22).padEnd(22)} ${e.other ? (e.arrival ? 'from ' : 'to ') + e.other : ''}`);
  console.log('\n~ = inferred: lost from view on short final, not seen on the ground.');
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) main().catch(e => { console.error('Error:', e.message); process.exit(1); });   /* only when run */
