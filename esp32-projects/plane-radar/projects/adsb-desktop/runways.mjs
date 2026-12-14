#!/usr/bin/env node
/*
 * ESP32 Plane Radar · which runway is in use, on the desktop first (ticket 24).
 *
 * The wind says which runway SHOULD be in use (weather.mjs, ticket 23).
 * This watches the traffic and says which one IS: an aircraft lined up
 * with a runway, low on final or climbing away, is a movement on it; the
 * last 4 movements vote (a tie keeps the answer it gave before). The board does exactly the same in
 * radar/main/runway_use.c (this file is that one, line for line).
 *
 *   node runways.mjs                    EGBB, live: every 5 s until Ctrl+C
 *   node runways.mjs EGLL               any airport the radar knows
 *   node runways.mjs KJFK --save        also keep what adsb.fi sends in captures/
 *   node runways.mjs EGBB --file captures/runways-EGBB-....jsonl
 *                                       replay a saved recording (fast)
 *   node runways.mjs --file fixtures/runways-synthetic.jsonl EGBB
 *                                       offline: made-up traffic, the awkward cases
 *
 * Live, it also asks aviationweather.gov once for the wind (weather.mjs),
 * to show whether the runway in use has a headwind or a tailwind.
 * adsb.fi: personal, non-commercial use, at most 1 request a second; we ask
 * every 5 s. Recordings stay in captures/ (Git ignores it): not republished.
 */
import { appendFileSync, existsSync, mkdirSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { findAirport, fetchWeather, windText } from './weather.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const UA = 'esp32-plane-radar-prototype/1.0';

/* ---------- runway_use.c, line for line ---------- */
const NEAR_NM = 6.0, PAST_FT = 1000, CLIMB_NM = 4.0, LINE_FT = 1000, WIDEN = 0.07, GUESS_FT = 3000, TRACK_DEG = 20;
const GLIDE_FT_NM = 350, GLIDE_PAD_FT = 400, ARR_MAX_FT = 3000, DEP_MAX_FT = 4000, CLIMB_FPM = 300, MIN_GS_KT = 40;
const POLLS = 2, STREAK_S = 60, AGAIN_S = 300, KEEP_S = 3600, AGREE_DEG = 30, FORGET_S = 300, TRACKS = 32, FT_PER_NM = 6076;
export const SEEN_MAX = 8, VOTES = 4;
const D2R = Math.PI / 180;

const angleBetween = (a, b) => { const d = Math.abs(a - b) % 360; return d > 180 ? 360 - d : d; };

export class RunwayUse {
  /* field: { code, lat, lon, elev, runways: [{ le, he, hdg, guessed, east, north, length }] } */
  reset(field) { this.f = field; this.tracks = []; this.seen = []; this.shown = -1; }
  way(r, end) { return (this.f.runways[r].hdg + (end ? 180 : 0)) % 360; }

  find(hex, now) {
    this.tracks = this.tracks.filter(t => now - t.fix <= FORGET_S || t.hex === hex);
    let t = this.tracks.find(x => x.hex === hex);
    if (t) return t;
    if (this.tracks.length >= TRACKS) {                       /* full: the longest unseen goes */
      const oldest = this.tracks.reduce((o, x) => (x.fix < o.fix ? x : o));
      this.tracks.splice(this.tracks.indexOf(oldest), 1);
    }
    t = { hex, fix: 0, agl: 0, rwy: -1, end: 0, arrival: false, streak: 0, streakAt: 0, counted: 0 };
    this.tracks.push(t);
    return t;
  }

  /* Is this position a movement? The nearest centreline wins (parallels). */
  classify(east, north, a, agl, climbing) {
    let best = 1e9, got = null;
    this.f.runways.forEach((ri, r) => {
      if (!ri.length) return;
      const half = ri.length / 2, extra = ri.guessed ? GUESS_FT : 0;
      for (let e = 0; e < 2; e++) {
        const d = this.way(r, e);
        if (angleBetween(a.track, d) > TRACK_DEG) continue;
        const x = east - ri.east, y = north - ri.north, s = Math.sin(d * D2R), c = Math.cos(d * D2R);
        const along = x * s + y * c, cross = Math.abs(x * c - y * s);
        const before = -half - along, beyond = along - half;
        if (!climbing && before > -PAST_FT && before <= NEAR_NM * FT_PER_NM && agl <= ARR_MAX_FT
            && agl <= GLIDE_PAD_FT + GLIDE_FT_NM * Math.max(before, 0) / FT_PER_NM
            && cross <= LINE_FT + WIDEN * Math.max(before, 0) + extra && cross < best) { best = cross; got = { rwy: r, end: e, arrival: true }; }
        if (climbing && along >= -half && beyond <= CLIMB_NM * FT_PER_NM && agl <= DEP_MAX_FT
            && cross <= LINE_FT + WIDEN * Math.max(beyond, 0) + extra && cross < best) { best = cross; got = { rwy: r, end: e, arrival: false }; }
      }
    });
    return got;
  }

  /* One poll: [{ hex, callsign, lat, lon, alt, ground, gs, track, vrate, posAge }], time in UTC seconds. */
  update(list, now) {
    if (!this.f.runways.length) return [];
    const k = Math.cos(this.f.lat * D2R), fresh = [];
    for (const a of list) {
      if (!a.hex || a.ground || a.gs < MIN_GS_KT) continue;
      if (a.alt < -2000 || a.alt > 60000 || !Number.isFinite(a.lat) || !Number.isFinite(a.lon)) continue;
      const agl = a.alt - this.f.elev;
      if (agl > DEP_MAX_FT) continue;
      const east = (a.lon - this.f.lon) * 60 * k * FT_PER_NM, north = (a.lat - this.f.lat) * 60 * FT_PER_NM;
      if (Math.hypot(east, north) > (NEAR_NM + 4) * FT_PER_NM) continue;
      const fix = now - Math.round(a.posAge);
      const t = this.find(a.hex, now);
      if (t.fix && fix <= t.fix) continue;                    /* the same old position again */
      const climbing = a.vrate > CLIMB_FPM || (t.fix && agl - t.agl >= 100);
      t.fix = fix; t.agl = agl;
      const m = this.classify(east, north, a, agl, climbing);
      if (!m) continue;
      if (t.streak && m.rwy === t.rwy && m.end === t.end && m.arrival === t.arrival && fix - t.streakAt <= STREAK_S) t.streak++;
      else Object.assign(t, m, { streak: 1 });
      t.streakAt = fix;
      if (t.streak >= POLLS && (t.counted === 0 || fix - t.counted >= AGAIN_S)) {
        t.counted = fix;
        const ri = this.f.runways[t.rwy];
        const s = { when: t.streakAt, arrival: t.arrival, rwy: t.rwy, end: t.end, name: t.end ? ri.he : ri.le, callsign: a.callsign || '?' };
        this.seen.unshift(s);
        this.seen.length = Math.min(this.seen.length, SEEN_MAX);
        fresh.push(s);
      }
    }
    return fresh;
  }

  get(now) {
    const out = { code: this.f.code, rwy: -1, end: 0, hdg: 0, names: '', votes: 0, of: 0, newest: this.seen[0]?.when ?? 0, seen: [...this.seen] };
    const voters = [];
    for (const s of this.seen) { if (voters.length >= VOTES || now - s.when > KEEP_S) break; voters.push(s); }
    if (!voters.length) { this.shown = -1; return out; }
    let win = 0, most = 0, kept = false;                       /* kept: the winner goes the way we said last time */
    voters.forEach((s, i) => {                                 /* newest first */
      const agree = voters.filter(o => angleBetween(this.way(s.rwy, s.end), this.way(o.rwy, o.end)) <= AGREE_DEG).length;
      const same = this.shown >= 0 && angleBetween(this.way(s.rwy, s.end), this.shown) <= AGREE_DEG;
      if (agree > most || (agree === most && same && !kept)) { most = agree; win = i; kept = same; }
    });                                                        /* a tie: what we said before, else the newest */
    const w = this.way(voters[win].rwy, voters[win].end), names = [];
    this.shown = w;
    for (const s of voters) if (angleBetween(w, this.way(s.rwy, s.end)) <= AGREE_DEG && !names.includes(s.name)) names.push(s.name);
    names.sort();                                              /* in order, so it doesn't jump about */
    return Object.assign(out, { rwy: voters[win].rwy, end: voters[win].end, hdg: Math.round(w) % 360, names: names.join(' '), votes: most, of: voters.length });
  }
}

/* ---------- adsb.fi's record -> the radar's fields (adsb_parse.c) ---------- */
export function fromAdsbFi(a) {
  if (typeof a.lat !== 'number' || typeof a.lon !== 'number') return null;
  const ground = a.alt_baro === 'ground', flight = (a.flight ?? '').trim(), reg = a.r ?? '';
  const blocked = ((a.dbFlags ?? 0) & (4 | 8)) !== 0;           /* privacy: PIA or LADD */
  const callsign = blocked ? (flight && flight !== reg ? flight : 'Blocked') : flight || reg || a.hex;
  return { hex: a.hex, callsign, lat: a.lat, lon: a.lon, ground, posAge: a.seen_pos ?? 0,
           alt: ground ? 0 : Math.trunc(typeof a.alt_baro === 'number' ? a.alt_baro : a.alt_geom ?? 0),
           gs: Math.trunc((a.gs ?? 0) + 0.5), track: Math.trunc((a.track ?? 0) + 0.5) % 360,
           vrate: Math.trunc(a.baro_rate ?? a.geom_rate ?? 0) };
}

export function fieldOf(a) {
  return { code: a.code, lat: a.lat, lon: a.lon, elev: a.elev, runways: a.runways.filter(r => r.length !== undefined) };
}

/* ---------- the terminal ---------- */
const C = process.stdout.isTTY ? { g: '\x1b[32m', a: '\x1b[33m', d: '\x1b[90m', x: '\x1b[0m' } : { g: '', a: '', d: '', x: '' };
const hhmm = t => new Date(t * 1000).toISOString().slice(11, 19) + 'Z';
const p3 = n => String(n).padStart(3, '0');

function verdict(r, wind) {
  if (r.rwy < 0) return `${C.d}In use: none seen yet${C.x}`;
  let w = '';
  if (wind && wind.wspd > 0 && wind.wdir >= 0) {
    const h = Math.round(wind.wspd * Math.cos((wind.wdir - r.hdg) * D2R));
    if (h) w = `, ${Math.abs(h)} kt ${h < 0 ? 'tailwind' : 'headwind'}`;
    if (h <= -1) return `${C.a}In use: ${r.names}${w}${C.x} (${r.votes} of the last ${r.of}, going ${p3(r.hdg)}° true)`;
  }
  return `${C.g}In use: ${r.names}${C.x}${w} (${r.votes} of the last ${r.of}, going ${p3(r.hdg)}° true)`;
}

async function main() {
  const args = process.argv.slice(2);
  const opt = k => { const i = args.indexOf(k); return i < 0 ? null : args.splice(i, 2)[1]; };
  const flag = k => { const i = args.indexOf(k); if (i >= 0) args.splice(i, 1); return i >= 0; };
  const file = opt('--file'), save = flag('--save');
  const a = findAirport(args[0] ?? 'EGBB');
  if (!a) { console.error(`Unknown airport: ${args[0]}`); process.exit(1); }
  if (!a.runways.length) { console.error(`${a.code}: no runways known`); process.exit(1); }
  if (a.runways[0].length === undefined || !a.runways.some(r => r.length)) {
    console.error('The airport table has no runway positions: they come with Lesson 24 (Pull first)'); process.exit(1);
  }
  const ru = new RunwayUse();
  ru.reset(fieldOf(a));
  console.log(`${a.code}  ${a.name}: ${a.runways.map(r => `${r.le}/${r.he} (${p3(r.hdg)}°${r.guessed ? ', position guessed' : ''})`).join(', ')}`);
  let shown = '';
  const poll = (list, now) => {
    for (const s of ru.update(list, now))
      console.log(`${hhmm(s.when)}  ${s.callsign.padEnd(8)} ${s.arrival ? 'landing on   ' : 'taking off on'} ${s.name}`);
    const r = ru.get(now), v = verdict(r, wind);
    if (v !== shown) { console.log(`${C.d}${hhmm(now)}${C.x}  ${v}`); shown = v; }
  };
  let wind = null;
  if (file) {                                                  /* a recording: one poll per line */
    for (const line of readFileSync(file, 'utf8').split('\n')) {
      if (!line.trim()) continue;
      const p = JSON.parse(line);
      if (p.wind) { wind = p.wind; continue; }                  /* (the fixture can set the wind) */
      poll((p.ac ?? []).map(fromAdsbFi).filter(Boolean), Math.floor(p.now / 1000));
    }
    return;
  }
  const got = await fetchWeather(a).catch(() => null);
  if (got) { wind = got.report; console.log(`Wind ${windText(wind)} (${got.report.station}${got.dist ? `, ${Math.round(got.dist)} nm away` : ''})`); }
  const out = join(HERE, 'captures', `runways-${a.code}-${new Date().toISOString().slice(0, 16).replace(/[:T]/g, '')}.jsonl`);
  if (save) { if (!existsSync(join(HERE, 'captures'))) mkdirSync(join(HERE, 'captures')); console.log(`Saving to ${out}`); }
  console.log(`${C.d}Watching aircraft within 12 nm of ${a.code}, every 5 s (Ctrl+C to stop)${C.x}`);
  for (;;) {
    try {
      const r = await fetch(`https://opendata.adsb.fi/api/v3/lat/${a.lat}/lon/${a.lon}/dist/12`, { headers: { 'User-Agent': UA } });
      if (r.ok) {
        const j = await r.json(), now = Math.floor((j.now ?? Date.now()) / 1000);
        if (save) appendFileSync(out, JSON.stringify({ now: j.now ?? Date.now(), ac: j.ac ?? [] }) + '\n');
        poll((j.ac ?? []).map(fromAdsbFi).filter(Boolean), now);
      } else console.log(`${C.d}adsb.fi: HTTP ${r.status}${C.x}`);
    } catch (e) { console.log(`${C.d}adsb.fi: ${e.message}${C.x}`); }
    await new Promise(res => setTimeout(res, 5000));
  }
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  main().catch(e => { console.error(e.message); process.exit(1); });
}
