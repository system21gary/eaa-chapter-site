#!/usr/bin/env node
/*
 * ESP32 Plane Radar · the airport's weather, on the desktop first (ticket 23).
 *
 * METAR (the weather now) and TAF (the forecast) from aviationweather.gov,
 * NOAA's Aviation Weather Center: free, no key, already decoded into JSON.
 * Then the sum a pilot does before landing: for each runway, how much of
 * the wind is along it (headwind) and how much across it (crosswind).
 * The board does exactly the same in radar/main/wx.c.
 *
 *   node weather.mjs                    EGBB, live
 *   node weather.mjs KALB               any airport the radar knows (code, ICAO or IATA)
 *   node weather.mjs 5B2                no METAR there: the nearest within 50 nm stands in
 *   node weather.mjs --file fixtures/weather-synthetic.json EGBB
 *                                       offline: made-up reports, the awkward cases
 *   node weather.mjs KALB --wind 300/25G35
 *                                       what if: the same runways, a wind you choose
 *   node weather.mjs --save KALB        also keep the raw reply in captures/
 *
 * Runways come from the radar's own table (radar/main/airports_data.c,
 * made by tools/make_airports.py from OurAirports): the same numbers the
 * board uses, directions in degrees TRUE, like METAR wind.
 *
 * Polite: one or two requests a run. aviationweather.gov asks for at most
 * 100 requests a minute and a User-Agent of our own.
 * For interest only: not a weather briefing.
 */
import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const API = 'https://aviationweather.gov/api/data/metar?format=json';
const UA = 'esp32-plane-radar-prototype/1.0';
const NEAR_NM = 50;                                   /* weather.h: WEATHER_NEAR_NM */
const HERE = dirname(fileURLToPath(import.meta.url));
const TABLE = join(HERE, '..', 'radar', 'main', 'airports_data.c');

/* ---------- the radar's airport table, read from its C source ---------- */
let airports = null;
export function loadAirports(file = TABLE) {
  if (airports) return airports;
  const c = readFileSync(file, 'utf8');
  const info = c.match(/RUNWAY_INFO\[\] = \{([\s\S]*?)\};/);
  if (!info) throw new Error('No RUNWAY_INFO in ' + file + ': it comes with Lesson 23 (Pull first)');
  /* le, he, hdg, approx; ticket 24 adds: guessed, east_ft, north_ft, length_ft */
  const rwy = [...info[1].matchAll(/\{"(\w*)","(\w*)",(\d+),(\d)(?:,(\d),(-?\d+),(-?\d+),(\d+))?\}/g)].map(m => ({
    le: m[1], he: m[2], hdg: +m[3], approx: m[4] === '1',
    guessed: m[5] === '1', east: +(m[6] ?? 0), north: +(m[7] ?? 0), length: +(m[8] ?? 0) }));
  const list = [...c.matchAll(/^\{"([^"]*)","([^"]*)","([^"]*)","([^"]*)",(-?[\d.]+)f,(-?[\d.]+)f,(-?\d+),(\d),(\d+),(\d+)\},$/gm)]
    .map(m => ({ code: m[1], icao: m[2], iata: m[3], name: m[4], lat: +m[5], lon: +m[6], elev: +m[7], runways: rwy.slice(+m[10], +m[10] + +m[9]) }));
  airports = list;
  return list;
}
export function findAirport(code) {                    /* airport_find(): code or ICAO first, then IATA */
  const c = code.toUpperCase(), list = loadAirports();
  return list.find(a => a.code === c || a.icao === c) ?? list.find(a => a.iata === c) ?? null;
}

/* ---------- geo.c's geo_flat(): distance in nm ---------- */
const D2R = Math.PI / 180;
export function flatNm(lat0, lon0, lat, lon) {
  const e = (lon - lon0) * 60 * Math.cos(lat0 * D2R), n = (lat - lat0) * 60;
  return Math.sqrt(e * e + n * n);
}

/* ---------- wx.c, line for line ---------- */
const num = v => (typeof v === 'number' && Number.isFinite(v)) ? v : null;
function visibility(v) {                                /* 4.97, "10+", "6+", "1/2", "1 1/2" */
  if (num(v) !== null) return v >= 0 ? { sm: v, plus: false } : { sm: -1, plus: false };
  if (typeof v !== 'string') return { sm: -1, plus: false };
  const m = v.match(/^\s*(\d+(?:\.\d+)?)(?:\/(\d+(?:\.\d+)?)|\s+(\d+)\/(\d+))?/);
  if (!m) return { sm: -1, plus: false };
  let sm = +m[1];
  if (m[2]) return { sm: +m[2] > 0 ? sm / +m[2] : -1, plus: false };
  if (m[3] && +m[4] > 0) sm += +m[3] / +m[4];
  return { sm, plus: v.includes('+') };
}
const saysMiles = raw => /(?:[0-9/])SM(?: |$)/.test(raw);
const ascii = s => (s ?? '').replace(/[^\x20-\x7e]/g, '?');

export function readReport(o) {                         /* read_report() */
  const wd = o.wdir;
  let wdir = typeof wd === 'number' && wd >= 0 && wd <= 360 ? Math.round(wd) % 360 : wd === 'VRB' ? -1 : -2;
  const wspd = num(o.wspd) !== null && o.wspd >= 0 && o.wspd < 300 ? Math.round(o.wspd) : -1;
  if (wspd === 0 && wdir === 0) wdir = -2;               /* 00000KT: calm, no direction */
  const v = visibility(o.visib), raw = ascii(o.rawOb).slice(0, 191);
  return {
    station: ascii(o.icaoId).slice(0, 4), lat: o.lat, lon: o.lon, obs: num(o.obsTime) ?? 0,
    wdir, wspd, wgst: num(o.wgst) > 0 && o.wgst < 300 ? Math.round(o.wgst) : 0,
    visib_sm: v.sm, visib_plus: v.plus,
    temp: num(o.temp) !== null && Math.abs(o.temp) < 100 ? o.temp : null,
    dewp: num(o.dewp) !== null && Math.abs(o.dewp) < 100 ? o.dewp : null,
    qnh: num(o.altim) > 850 && o.altim < 1100 ? o.altim : 0,
    cat: ['VFR', 'MVFR', 'IFR', 'LIFR'].includes(o.fltCat) ? o.fltCat : '',
    weather: ascii(o.wxString).slice(0, 23), cover: ascii(o.cover).slice(0, 5),
    clouds: (Array.isArray(o.clouds) ? o.clouds : []).filter(c => c && c.cover).slice(0, 4)
      .map(c => ({ cover: ascii(c.cover).slice(0, 3), base: num(c.base) !== null && c.base >= 0 && c.base < 100000 ? Math.round(c.base) : -1 })),
    vertVis: num(o.vertVis) !== null && o.vertVis >= 0 ? Math.round(o.vertVis) : -1,
    us: saysMiles(raw), raw, taf: ascii(o.rawTaf).slice(0, 1023),
  };
}

/* wx_parse_nearest(): the nearest report (with a wind) within maxNm. */
export function nearest(list, lat, lon, maxNm = NEAR_NM) {
  let best = null, bestNm = maxNm;
  for (const o of Array.isArray(list) ? list : []) {
    if (!o || num(o.lat) === null || num(o.lon) === null || num(o.wspd) === null) continue;
    const d = flatNm(lat, lon, o.lat, o.lon);
    if (d <= bestNm) { bestNm = d; best = o; }
  }
  return best ? { report: readReport(best), dist: bestNm } : null;
}

/* wx_components(): head = speed x cos(angle), cross = speed x sin(angle) (+ from the right). */
export function components(windFrom, speed, runway) {
  const a = (windFrom - runway) * D2R;
  return { head: speed * Math.cos(a), cross: speed * Math.sin(a) };
}

/* whole_kt(): whole knots; an exact half away from zero, whatever the last decimal. */
export const wholeKt = x => Math.sign(x) * Math.round(Math.abs(x) + 0.001) || 0;

/* wx_runways(): each runway's into-wind end, most headwind first, in whole knots. */
export function runways(w, airport) {
  const wind = w.wspd > 0 && w.wdir >= 0, out = [];
  airport.runways.forEach((r, idx) => {
    const ends = [{ name: r.le, hdg: r.hdg % 360 }, { name: r.he, hdg: (r.hdg + 180) % 360 }]
      .map(e => ({ ...e, idx, approx: r.approx, head: 0, cross: 0, gustCross: 0 }));
    if (wind) for (const e of ends) {
      Object.assign(e, components(w.wdir, w.wspd, e.hdg));
      if (w.wgst > w.wspd) e.gustCross = components(w.wdir, w.wgst, e.hdg).cross;
    }
    const into = wind && ends[1].head > ends[0].head + 0.05 ? ends[1] : ends[0];   /* a tie: its first end */
    for (const k of ['head', 'cross', 'gustCross']) into[k] = wholeKt(into[k]);
    out.push(into);
  });
  if (wind) out.sort((a, b) => b.head - a.head);      /* stable, like the board's insertion sort */
  return { list: out, best: wind && out.length ? 0 : -1 };
}

const p2 = n => String(n).padStart(2, '0'), p3 = n => String(n).padStart(3, '0');
export function windText(w) {
  if (w.wspd < 0) return 'Not reported';
  if (w.wspd === 0) return 'Calm';
  if (w.wdir === -2) return `${w.wspd} kt, direction missing`;
  const g = w.wgst > w.wspd;
  if (w.wdir === -1) return g ? `VRB ${w.wspd}G${w.wgst} kt` : `VRB ${w.wspd} kt`;
  return `${p3(w.wdir || 360)}/${p2(w.wspd)}${g ? 'G' + p2(w.wgst) : ''} kt`;
}
const cround = x => Math.sign(x) * Math.round(Math.abs(x));   /* C's lroundf: halves away from zero */
export function visText(w) {
  const sm = w.visib_sm;
  if (sm < 0) return '-';
  if (w.us) {
    if (w.visib_plus) return `${sm.toFixed(0)}+ SM`;
    for (const [v, t] of [[0.25, '1/4'], [0.5, '1/2'], [0.75, '3/4']]) if (Math.abs(sm - v) < 0.01) return t + ' SM';
    return sm < 3 && Math.abs(sm - Math.round(sm)) > 0.05 ? `${sm.toFixed(1)} SM` : `${sm.toFixed(0)} SM`;
  }
  if (w.visib_plus && sm >= 6) return '10 km+';
  const m = cround(sm * 1609.34);
  if (m >= 5000) return `${Math.floor((m + 500) / 1000)} km`;
  if (m >= 800) return `${Math.floor((m + 50) / 100) * 100} m`;
  return `${Math.floor((m + 25) / 50) * 50} m`;
}
export function cloudText(w) {
  if (w.cover === 'CAVOK') return 'CAVOK';
  if (!w.clouds.length) {
    if (w.vertVis >= 0) return `Sky hidden, VV ${w.vertVis} ft`;
    return { CLR: 'Sky clear', SKC: 'Sky clear', NSC: 'No significant cloud', NCD: 'No cloud detected' }[w.cover] ?? '-';
  }
  return w.clouds.map(c => c.base >= 0 ? `${c.cover} ${c.base}` : c.cover).join(', ') + ' ft';
}
export function tempText(w) {
  if (w.temp === null) return '-';
  return w.dewp === null ? `${cround(w.temp)}°C` : `${cround(w.temp)}°C, dew ${cround(w.dewp)}°C`;
}
export function qnhText(w) {
  if (w.qnh <= 0) return '-';
  return w.us ? `${(w.qnh / 33.8639).toFixed(2)} in (${cround(w.qnh)})` : `QNH ${Math.floor(w.qnh + 0.001)}`;
}

/* ---------- the network ---------- */
async function ask(query, save) {
  const r = await fetch(API + query, { headers: { 'User-Agent': UA } });
  if (r.status === 204) return [];                      /* "no report": a real answer */
  if (!r.ok) throw new Error(`aviationweather.gov said HTTP ${r.status}${r.status >= 500 ? ' (busy: try again in a minute)' : ''}`);
  const text = await r.text();
  if (save) {
    mkdirSync(join(HERE, 'captures'), { recursive: true });
    const f = join(HERE, 'captures', `weather-${new Date().toISOString().replace(/[:.]/g, '-')}.json`);
    writeFileSync(f, text);
    console.log('Saved', f);
  }
  return JSON.parse(text);
}

/* weather.c's two steps: its own report; if none, the nearest in a box ~100 nm across. */
export async function fetchWeather(a, save = false) {
  if (a.icao) {
    const own = await ask(`&taf=true&ids=${a.icao}`, save);
    const got = nearest(own, a.lat, a.lon);
    if (got) return { ...got, dist: got.report.station === a.icao ? 0 : got.dist };
  }
  const dlat = NEAR_NM / 60, dlon = dlat / Math.max(Math.cos(a.lat * D2R), 0.1);
  const box = [Math.max(a.lat - dlat, -90), Math.max(a.lon - dlon, -180), Math.min(a.lat + dlat, 90), Math.min(a.lon + dlon, 180)].map(v => v.toFixed(3));
  const near = nearest(await ask(`&bbox=${box.join(',')}`, save), a.lat, a.lon);
  if (!near) return null;
  await new Promise(r => setTimeout(r, 1000));          /* polite: a second apart */
  const again = nearest(await ask(`&taf=true&ids=${near.report.station}`, save), a.lat, a.lon);
  return again ?? near;                                  /* its TAF too, if it answers */
}

/* ---------- the screen, in a terminal ---------- */
const C = process.stdout.isTTY ? { g: '\x1b[32m', a: '\x1b[33m', b: '\x1b[36m', d: '\x1b[90m', x: '\x1b[0m', bl: '\x1b[34m', r: '\x1b[31m', m: '\x1b[35m' } : { g: '', a: '', b: '', d: '', x: '', bl: '', r: '', m: '' };
const CATC = { VFR: C.g, MVFR: C.bl, IFR: C.r, LIFR: C.m };

export function show(a, got, now = Date.now() / 1000) {
  const lines = [];
  if (!got) { lines.push(`${a.code}: no METAR within ${NEAR_NM} nm`); return lines.join('\n'); }
  const w = got.report, z = new Date(w.obs * 1000), age = Math.floor((now - w.obs) / 60);
  lines.push(`${a.code}  ${a.name}`);
  lines.push(`${w.station}  ${CATC[w.cat] ?? ''}${w.cat}${C.x}  ${C.d}observed ${p2(z.getUTCHours())}:${p2(z.getUTCMinutes())}Z, ${age} min ago${C.x}`);
  if (got.dist > 0) lines.push(`${C.a}${a.code} has none: from ${w.station}, ${Math.round(got.dist)} nm${C.x}`);
  lines.push(`Wind   ${windText(w)}`);
  lines.push(`Vis    ${visText(w)}${w.weather ? '  ' + w.weather : ''}`);
  lines.push(`Cloud  ${cloudText(w)}`);
  lines.push(`Temp   ${tempText(w)}     ${qnhText(w)}`);
  const rw = runways(w, a);
  if (!rw.list.length) lines.push(`${C.d}No runways known here${C.x}`);
  else if (rw.best < 0) lines.push(`${C.d}${w.wspd === 0 ? 'Calm: any runway' : 'No steady wind: no favourite'}${C.x}`);
  else {
    lines.push(`${C.d}Rwy   true   Head   Cross${C.x}`);
    rw.list.forEach((e, i) => {
      const c = Math.abs(cround(e.cross)), g = Math.abs(cround(e.gustCross)), side = c === 0 ? '' : e.cross > 0 ? ' R' : ' L';
      const name = (e.approx ? '~' : '') + e.name, head = cround(e.head);
      lines.push(`${i === rw.best ? C.g : ''}${name.padEnd(5)}${C.x} ${p3(e.hdg)}  ${head < 0 ? C.a : ''}${String(head).padStart(5)}${C.x}   ${Math.max(c, g) >= 15 ? C.a : ''}${c}${side}${g > c ? ', G' + g : ''}${C.x}`);
    });
    lines.push(`${C.d}Head: + into the wind, - a tailwind. Cross: L or R, the side it comes from. ~: direction from the runway number only.${C.x}`);
  }
  lines.push(`${C.d}METAR${C.x} ${C.b}${w.raw}${C.x}`);
  if (w.taf) lines.push(`${C.d}TAF${C.x}   ${C.b}${w.taf}${C.x}`);
  lines.push(`${C.d}Data: aviationweather.gov (NOAA). For interest: not a briefing.${C.x}`);
  return lines.join('\n');
}

async function main() {
  const args = process.argv.slice(2);
  const opt = k => { const i = args.indexOf(k); return i < 0 ? null : args.splice(i, 2)[1]; };
  const flag = k => { const i = args.indexOf(k); if (i >= 0) args.splice(i, 1); return i >= 0; };
  const file = opt('--file'), wind = opt('--wind'), save = flag('--save');
  const a = findAirport(args[0] ?? 'EGBB');
  if (!a) { console.error(`Unknown airport: ${args[0]}`); process.exit(1); }
  let got;
  if (file) got = nearest(JSON.parse(readFileSync(file, 'utf8')), a.lat, a.lon);
  else got = await fetchWeather(a, save);
  if (got && file && got.report.station === a.icao) got.dist = 0;
  if (got && wind) {                                     /* what if: 300/25G35, VRB05, calm */
    const m = wind.toUpperCase().match(/^(\d{1,3}|VRB)\/?(\d{1,2})(?:G(\d{1,2}))?$/);
    if (!m && wind.toLowerCase() !== 'calm') { console.error('--wind looks like 300/25 or 300/25G35'); process.exit(1); }
    Object.assign(got.report, m ? { wdir: m[1] === 'VRB' ? -1 : +m[1] % 360, wspd: +m[2], wgst: m[3] ? +m[3] : 0 } : { wdir: -2, wspd: 0, wgst: 0 });
    console.log(`(What if: the wind set to ${windText(got.report)})`);
  }
  console.log(show(a, got, file ? (got?.report.obs ?? 0) + 12 * 60 : Date.now() / 1000));
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  main().catch(e => { console.error(e.message); process.exit(1); });
}
