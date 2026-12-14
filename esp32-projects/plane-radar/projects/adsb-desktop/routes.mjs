#!/usr/bin/env node
/*
 * ESP32 Plane Radar · route lookups prototype (ticket 14, GJA-1021).
 *
 * ADS-B carries no route. hexdb.io can often tell us one from the callsign,
 * but route databases go out of date (airlines reuse callsigns), so every
 * route is checked against where the aircraft actually is. The board does
 * exactly the same in route_info.c.
 *
 *   node routes.mjs --offline        made-up aircraft and answers: no network at all
 *   node routes.mjs                  live: adsb.fi around EGBB (50 nm), routes from hexdb.io
 *   node routes.mjs KALB 25          another centre and range (nm)
 *   node routes.mjs --max 25         look up more aircraft (default 12)
 *
 * Polite by design: one lookup per callsign ever (answers are kept in
 * captures/routes-cache.json, which Git ignores), at most one a second.
 * Data: adsb.fi (https://adsb.fi) and hexdb.io (https://hexdb.io).
 */
import { pathToFileURL } from 'node:url';
import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';

const ADSB = 'https://opendata.adsb.fi/api/v3';
const HEXDB = 'https://hexdb.io/api/v2/routes/';
const UA = 'esp32-plane-radar-prototype/1.0';
const CACHE = 'captures/routes-cache.json';
const AIRPORTS = { EGBB: [52.453899, -1.748030], EGNX: [52.8311, -1.32806], KALB: [42.748299, -73.801697] };
const PIA = 4, LADD = 8;

/* ---------- route_info.c, line for line ---------- */
export function callsignOk(cs) { return /^[A-Z]{3}[0-9][A-Z0-9]{0,4}$/.test(cs); }

export function shortName(name) {
  let s = (name ?? '').normalize('NFKD').replace(/[̀-ͯ]/g, '')      /* accents off */
    .replace(/[–—]/g, '-').replace(/[‘’]/g, "'")
    .replace(/Ł/g, 'L').replace(/ł/g, 'l').replace(/Ø/g, 'O').replace(/ø/g, 'o').replace(/ß/g, 's')
    .replace(/\([^)]*\)/g, '');
  for (const d of [' International Airport', ' Intl Airport', ' Airport', ' International', " Int'l"]) s = s.split(d).join('');
  return s.replace(/[^\x20-\x7e]/g, '?').trimEnd().slice(0, 31);
}

const R2D = 180 / Math.PI, D2R = Math.PI / 180, EARTH_NM = 3440.065;
function gc(lat1, lon1, lat2, lon2) {
  const p1 = lat1 * D2R, p2 = lat2 * D2R, dl = (lon2 - lon1) * D2R;
  const h = Math.sin((p2 - p1) / 2) ** 2 + Math.cos(p1) * Math.cos(p2) * Math.sin(dl / 2) ** 2;
  return { d: 2 * Math.asin(Math.sqrt(h)),
           b: Math.atan2(Math.sin(dl) * Math.cos(p2), Math.cos(p1) * Math.sin(p2) - Math.sin(p1) * Math.cos(p2) * Math.cos(dl)) };
}
/* Cross-track (off the line) and beyond-the-ends distances, nm. */
export function offset(r, lat, lon) {
  const a = gc(r.from.lat, r.from.lon, lat, lon), l = gc(r.from.lat, r.from.lon, r.to.lat, r.to.lon);
  const xt = Math.asin(Math.sin(a.d) * Math.sin(a.b - l.b));
  let at = Math.acos(Math.max(-1, Math.min(1, Math.cos(a.d) / Math.cos(xt))));
  const turn = ((a.b - l.b + 3 * Math.PI) % (2 * Math.PI)) - Math.PI;
  if (Math.abs(turn) > Math.PI / 2) at = -at;
  const beyond = at < 0 ? -at : at > l.d ? at - l.d : 0;
  return { off: Math.abs(xt) * EARTH_NM, beyond: beyond * EARTH_NM, length: l.d * EARTH_NM };
}
export function fits(r, lat, lon) {
  if (!r?.found) return false;
  const o = offset(r, lat, lon);
  return o.off <= Math.max(50, o.length * 0.05) && o.beyond <= 50;
}
/* A hexdb.io v2 reply -> the same fields as route_t. */
export function parseRoute(j) {
  const ap = a => a && typeof a.latitude === 'number' && a.icao
    ? { icao: a.icao, iata: a.iata ?? '', name: shortName(a.name), lat: a.latitude, lon: a.longitude } : null;
  const from = ap(j?.origin), to = ap(j?.destination);
  return from && to ? { found: true, from, to } : null;
}

/* ---------- the program ---------- */
const sleep = ms => new Promise(r => setTimeout(r, ms));
function geoFlat(lat0, lon0, lat, lon) {        /* geo.c, for the distance column */
  const e = (lon - lon0) * 60 * Math.cos(lat0 * D2R), n = (lat - lat0) * 60;
  return Math.hypot(e, n);
}
const pad = (s, n) => String(s).padEnd(n).slice(0, n);

async function main() {
  const args = process.argv.slice(2);
  const offline = args.includes('--offline');
  const maxAt = args.indexOf('--max');
  const max = maxAt >= 0 ? Number(args[maxAt + 1]) : 12;
  const words = args.filter((a, i) => !a.startsWith('--') && args[i - 1] !== '--max');
  const code = (words[0] ?? 'EGBB').toUpperCase(), range = Number(words[1] ?? 50);
  const [lat0, lon0] = AIRPORTS[code] ?? AIRPORTS.EGBB;

  let ac, answers = null;
  if (offline) {
    const fx = JSON.parse(readFileSync(new URL('./fixtures/routes-synthetic.json', import.meta.url)));
    ac = fx.ac; answers = fx.routes;
    console.log('Offline: made-up aircraft and made-up hexdb.io answers (fixtures/routes-synthetic.json)\n');
  } else {
    const url = `${ADSB}/lat/${lat0}/lon/${lon0}/dist/${range}`;
    const res = await fetch(url, { headers: { 'User-Agent': UA } });
    if (!res.ok) throw new Error(`adsb.fi: HTTP ${res.status}`);
    ac = (await res.json()).ac ?? [];
    console.log(`adsb.fi: ${ac.length} aircraft within ${range} nm of ${code}\n`);
  }
  const cache = !offline && existsSync(CACHE) ? JSON.parse(readFileSync(CACHE, 'utf8')) : {};
  const list = ac.filter(a => typeof a.lat === 'number')
    .map(a => ({ a, cs: (a.flight ?? '').trim(), blocked: ((a.dbFlags ?? 0) & (PIA | LADD)) !== 0, dist: geoFlat(lat0, lon0, a.lat, a.lon) }))
    .sort((x, y) => x.dist - y.dist).slice(0, max);

  console.log(`${pad('Callsign', 9)} ${pad('Type', 22)} ${pad('hexdb.io says', 42)} ${pad('Off line', 13)} Screen shows`);
  let asked = 0, last = 0;
  for (const { a, cs, blocked } of list) {
    const type = a.desc || a.t || '';
    let says = '', off = '', shows;
    if (blocked)              { says = '(not asked: privacy-blocked)'; shows = 'Route unknown'; }
    else if (!callsignOk(cs)) { says = '(not asked: not an airline callsign)'; shows = 'Route unknown'; }
    else {
      let r;
      if (cs in cache) r = cache[cs];
      else if (offline) r = answers[cs] ? parseRoute(answers[cs]) : { found: false };
      else {
        const wait = last + 1000 - Date.now(); if (wait > 0) await sleep(wait);   /* polite: 1 a second */
        last = Date.now(); asked++;
        const res = await fetch(HEXDB + cs, { headers: { 'User-Agent': UA } });
        if (res.status === 200) r = parseRoute(await res.json()) ?? { found: false };
        else if (res.status === 404) r = { found: false };
        else { says = `(lookup failed: HTTP ${res.status})`; r = null; }
        if (r) cache[cs] = r;                              /* remember answers, never errors */
      }
      if (r && !r.found) says = 'no route known';
      if (r?.found) {
        const o = offset(r, a.lat, a.lon);
        says = `${r.from.icao}-${r.to.icao} ${r.from.name} > ${r.to.name}`;
        off = `${Math.round(o.off)} nm${o.beyond > 0 ? ` +${Math.round(o.beyond)}` : ''}`;
      }
      shows = fits(r, a.lat, a.lon) ? `${r.from.iata || r.from.icao} - ${r.to.iata || r.to.icao}` : 'Route unknown';
    }
    console.log(`${pad(cs || '-', 9)} ${pad(type, 22)} ${pad(says, 42)} ${pad(off, 13)} ${shows}`);
  }
  if (!offline) {
    mkdirSync('captures', { recursive: true });
    writeFileSync(CACHE, JSON.stringify(cache, null, 1));
    console.log(`\n${asked} new lookups (one a second); ${Object.keys(cache).length} callsigns remembered in ${CACHE}.`);
  }
  console.log('"Off line": distance from the straight line between the airports (+ = past the end).');
  console.log('A route is shown only if it fits: within 50 nm of the line (5% of its length on long flights), no more than 50 nm past either end.');
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {   /* only when run, not when imported */
  main().catch(e => { console.error('Error:', e.message); process.exit(1); });
}
