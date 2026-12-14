#!/usr/bin/env node
/*
 * ESP32 Plane Radar · desktop ADS-B prototype (ticket 11, GJA-1018).
 *
 * Prove the data feed on the PC before the board ever touches it:
 * fetch adsb.fi, turn each record into the radar's aircraft fields, work out
 * distance and bearing with the SAME formula as geo.c, and print the list
 * the radar would show. adsb.fi also reports its own distance/direction
 * (dst/dir), so every line checks our maths against an independent source.
 *
 *   node adsb.mjs                    live around EGBB, 25 nm, every 5 s
 *   node adsb.mjs KALB 50            another centre and range (nm)
 *   node adsb.mjs --once             one fetch, then stop
 *   node adsb.mjs --save             also keep each raw response in captures/
 *   node adsb.mjs --file fixtures/synthetic.json    parse a saved file, no network
 *
 * Data: adsb.fi open data (https://adsb.fi). Personal, non-commercial use;
 * the public API allows at most 1 request per second. We ask every 5 s.
 * No packages needed: Node 18 or newer has fetch() built in.
 */
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';

const API = process.env.ADSB_API ?? 'https://opendata.adsb.fi/api/v3';   /* override only for testing */
const POLL_S = 5;                    /* spec: poll every 5 seconds          */
const STALE_S = 15;                  /* spec: STALE after 15 s with no data */
const TRANSITION_ALT_FT = 6000;      /* same as traffic.h (UK; confirm in the AIP) */
const UA = 'esp32-plane-radar-prototype/1.0';

/* The same airports as airports.c. */
const AIRPORTS = {
  EGBB: [52.453899, -1.748030], BHX: [52.453899, -1.748030],
  EGNX: [52.831100, -1.328060], EGBO: [52.517502, -2.259440],
  EGBW: [52.189353, -1.614089], EGBJ: [51.894199, -2.167220],
  KALB: [42.748299, -73.801697], '4B0': [42.560699, -73.833900], '5B2': [43.051300, -73.861198],
};

/* ---------- geo.c, line for line ---------- */
const DEG2RAD = Math.PI / 180;
function geoFlat(lat0, lon0, lat, lon) {
  const east = (lon - lon0) * 60 * Math.cos(lat0 * DEG2RAD);
  const north = (lat - lat0) * 60;
  let b = Math.atan2(east, north) / DEG2RAD;
  if (b < 0) b += 360;
  return { dist: Math.hypot(east, north), bearing: Math.round(b) % 360 };
}

/* ---------- one adsb.fi record -> the radar's aircraft fields ---------- */
const PIA = 4, LADD = 8;             /* dbFlags bits: privacy programmes */

/* What to call it on screen. A privacy-blocked aircraft whose callsign IS its
 * registration (common for private jets: "N12345") would reveal the tail, so
 * it becomes "Blocked". Otherwise: callsign, else registration, else hex. */
function callsignFor(a, blocked) {
  const flight = (a.flight ?? '').trim();
  if (blocked) return flight && flight !== a.r ? flight : 'Blocked';
  return flight || a.r || a.hex || '?';
}
export function parseAircraft(a, lat0, lon0) {
  if (typeof a.lat !== 'number' || typeof a.lon !== 'number') return null;   /* no position: can't plot */
  const ground = a.alt_baro === 'ground';            /* GOTCHA: a string, not a number */
  const blocked = ((a.dbFlags ?? 0) & (PIA | LADD)) !== 0;
  const { dist, bearing } = geoFlat(lat0, lon0, a.lat, a.lon);
  return {
    hex: a.hex ?? '',
    callsign: callsignFor(a, blocked),
    reg: blocked ? 'Blocked' : (a.r ?? ''),           /* never guess a blocked tail */
    type: a.t ?? '',
    lat: a.lat, lon: a.lon,
    alt: ground ? 0 : (typeof a.alt_baro === 'number' ? a.alt_baro : null),
    ground,
    gs: Math.round(a.gs ?? 0),
    track: Math.round(a.track ?? 0),
    vrate: a.baro_rate ?? a.geom_rate ?? 0,
    squawk: a.squawk ?? '',
    blocked,
    dist, bearing,
    apiDist: a.dst, apiDir: a.dir,                    /* adsb.fi's own figures, to compare */
    seenPos: a.seen_pos ?? 0,
  };
}

/* ---------- traffic.c, line for line ---------- */
function formatAltitude(a) {
  if (a.ground) return 'GND';
  if (a.alt === null) return '?';
  if (a.alt > TRANSITION_ALT_FT) return 'FL' + String(Math.floor((a.alt + 50) / 100)).padStart(3, '0');
  if (a.alt >= 1000) return `${Math.floor(a.alt / 1000)},${String(a.alt % 1000).padStart(3, '0')}`;
  return String(a.alt);
}
const climbSign = a => (a.ground ? 0 : a.vrate > 300 ? 1 : a.vrate < -300 ? -1 : 0);
const isEmergency = a => ['7500', '7600', '7700'].includes(a.squawk);
const sortRadar = list => list.sort((x, y) => (x.ground !== y.ground ? (x.ground ? 1 : -1) : x.dist - y.dist));

/* ---------- print the list the radar would show ---------- */
function show(raw, centre, label, rangeNm, extra) {
  const records = raw.ac ?? raw.aircraft ?? [];
  const list = sortRadar(records.map(a => parseAircraft(a, ...centre)).filter(Boolean));
  const noPos = records.length - list.length;          /* can't be plotted: no lat/lon yet */
  const ageS = raw.now ? (Date.now() - raw.now) / 1000 : null;
  console.log(`\nadsb.fi · ${label} ${centre[0].toFixed(4)},${centre[1].toFixed(4)} · range ${rangeNm} nm` +
    ` (fetch ${Math.ceil(rangeNm * 1.25)} nm) · ${list.length} aircraft${noPos ? ` (+${noPos} without position)` : ''}${extra ? ' · ' + extra : ''}` +
    (ageS !== null ? ` · data age ${ageS.toFixed(1)} s` : ''));
  console.log('Flight   Reg       Type  Alt     ↕   GS  Trk   Dist  Brg | adsb.fi  dst   dir |  Δnm');
  let worst = 0;
  for (const a of list) {
    const arrow = ['▼', ' ', '▲'][climbSign(a) + 1];
    const mark = isEmergency(a) ? `  EMERGENCY ${a.squawk}` : a.blocked ? '  (privacy-blocked)' : '';
    let cmp = '                 |      ';
    if (typeof a.apiDist === 'number') {
      const d = Math.abs(a.dist - a.apiDist);
      worst = Math.max(worst, d);
      cmp = `        ${a.apiDist.toFixed(1).padStart(5)} ${String(Math.round(a.apiDir ?? 0)).padStart(3, '0')}  | ${d.toFixed(2).padStart(5)}`;
    }
    console.log(`${a.callsign.padEnd(8)} ${a.reg.padEnd(9)} ${a.type.padEnd(4)}  ${formatAltitude(a).padStart(6)}  ${arrow} ` +
      `${String(a.gs).padStart(4)} ${String(a.track).padStart(3, '0')}  ${a.dist.toFixed(1).padStart(5)}  ${String(a.bearing).padStart(3, '0')} |${cmp}${mark}`);
  }
  if (list.length && worst > 0) console.log(`Largest difference from adsb.fi's own distance: ${worst.toFixed(2)} nm`);
  console.log('Data: adsb.fi (https://adsb.fi), personal non-commercial use.');
  return list;
}

/* ---------- live loop with polite back-off ---------- */
async function main() {
  const args = process.argv.slice(2);
  const flag = f => args.includes(f);
  const fileIdx = args.indexOf('--file');
  const plain = args.filter((a, i) => !a.startsWith('--') && i !== fileIdx + 1);
  const code = (plain[0] ?? 'EGBB').toUpperCase();
  const centre = AIRPORTS[code];
  if (!centre) { console.error(`Unknown code ${code}. Known: ${Object.keys(AIRPORTS).join(' ')}`); process.exit(1); }
  const rangeNm = Number(plain[1] ?? 25);

  if (fileIdx >= 0) {                                  /* offline: parse a saved response */
    show(JSON.parse(readFileSync(args[fileIdx + 1], 'utf8')), centre, code, rangeNm, `file ${args[fileIdx + 1]}`);
    return;
  }
  const url = `${API}/lat/${centre[0]}/lon/${centre[1]}/dist/${Math.ceil(rangeNm * 1.25)}`;   /* dist is in nm */
  let delayS = POLL_S, lastGood = 0;
  for (;;) {
    const t0 = Date.now();
    try {
      const res = await fetch(url, { headers: { 'User-Agent': UA } });
      if (res.status === 429) throw new Error('HTTP 429 too many requests');
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const raw = await res.json();
      lastGood = Date.now();
      delayS = POLL_S;                                  /* success: back to every 5 s */
      show(raw, centre, code, rangeNm, `fetched in ${((Date.now() - t0) / 1000).toFixed(2)} s`);
      if (flag('--save')) {
        mkdirSync('captures', { recursive: true });
        const name = `captures/${code}_${new Date().toISOString().replace(/[:.]/g, '-')}.json`;
        writeFileSync(name, JSON.stringify(raw, null, 1));
        console.log(`Saved ${name}`);
      }
    } catch (err) {
      delayS = Math.min(delayS * 2, 60);                /* back off: 10, 20, 40, 60 s */
      const stale = lastGood ? (Date.now() - lastGood) / 1000 > STALE_S : true;
      console.log(`\n${stale ? 'STALE · ' : ''}${err.message}. Next try in ${delayS} s.`);
    }
    if (flag('--once')) break;
    await new Promise(r => setTimeout(r, delayS * 1000));
  }
}
main();
