#!/usr/bin/env node
/*
 * ESP32 Plane Radar · the airport's own weather station, on the desktop first (ticket 25).
 *
 * Saratoga County (5B2) has an AWOS that measures every minute but sends
 * nothing to aviationweather.gov, so Lesson 23 showed Albany's (18 nm away).
 * Its maker, SAI, shows it on a web page, and the page gets its numbers from
 * webgetjson.php: about 1.4 KB of JSON with a METAR made fresh each minute.
 * We read that one line (metar.mjs) and nothing else: the JSON's
 * "timestamp" comes from the server's clock, which was 14 hours out.
 * The board does exactly the same in radar/main/awos.c and metar.c.
 *
 *   node awos.mjs                       5B2 now: its own weather, and Albany's for comparison
 *   node awos.mjs --watch               one line a minute (Ctrl+C to stop)
 *   node awos.mjs --watch --save        ... and keep each reply in captures/ (personal use)
 *   node awos.mjs --file fixtures/awos-5b2-synthetic.jsonl
 *                                       offline: made-up replies, the awkward minutes
 *
 * Not a published service, and "advisory use only": for interest, never a
 * briefing. Polite: once a minute at most (the web page asks every 6 s).
 */
import { appendFileSync, mkdirSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { parseMetar } from './metar.mjs';
import { findAirport, fetchWeather, windText, visText, cloudText, tempText, qnhText, runways } from './weather.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const UA = 'esp32-plane-radar-prototype/1.0';
export const AWOS_EVERY_S = 60;                       /* awos.h */
export const AWOS_FRESH_S = 20 * 60;

/* awos.c's AWOS_SITES: the airport's code in the radar's table, and where its page gets its data. */
export const AWOS_SITES = { '5B2': 'https://online.saiawos.com/5B2/desktop/webgetjson.php' };
export const awosUrl = code => AWOS_SITES[code] ?? null;

/* awos_parse(): the METAR line of a webgetjson.php reply; null if there's none, or it has no wind. */
export function parseAwos(text, now) {
  let o;
  try { o = JSON.parse(text); } catch { return null; }
  if (!o || typeof o !== 'object' || Array.isArray(o) || typeof o.metar !== 'string') return null;
  const w = parseMetar(o.metar, now);
  return w && w.wspd >= 0 ? w : null;                 /* an "M" minute (MMMMMKT): keep the last */
}

async function ask(url) {
  const r = await fetch(url, { headers: { 'User-Agent': UA } });
  if (!r.ok) throw new Error(`the AWOS page said HTTP ${r.status}`);
  return r.text();
}

const C = process.stdout.isTTY ? { g: '\x1b[32m', a: '\x1b[33m', b: '\x1b[36m', d: '\x1b[90m', x: '\x1b[0m' } : { g: '', a: '', b: '', d: '', x: '' };
const p2 = n => String(n).padStart(2, '0');
const hhmm = t => { const z = new Date(t * 1000); return `${p2(z.getUTCHours())}:${p2(z.getUTCMinutes())}Z`; };

/* The favoured runway and its headwind, as the board's Wx tab works it out. */
function favourite(w, a) {
  const rw = runways(w, a);
  if (!rw.list.length) return 'no runways known';
  if (rw.best < 0) return w.wspd === 0 ? 'calm: any runway' : 'no steady wind';
  const e = rw.list[rw.best], c = Math.abs(e.cross);
  return `${e.name}: ${e.head} kt head, ${c}${c ? (e.cross > 0 ? ' R' : ' L') : ''} cross`;
}

/* One line, for --watch and --file. */
export function line(w, a) {
  return `${hhmm(w.obs)}  ${windText(w).padEnd(13)} ${visText(w).padEnd(7)} ${cloudText(w).padEnd(24)} ${tempText(w).padEnd(15)} ${qnhText(w).padEnd(15)} ${favourite(w, a)}`;
}

/* What the board would do with this minute's reply (weather.c, step 3). */
let shownObs = 0;
function say(w, last, t, a) {
  if (!last || t - last.obs > AWOS_FRESH_S)
    return `${C.a}${hhmm(t)}  nothing new for over 20 min: the board goes back to the nearest METAR${C.x}`;
  if (!w) return `${C.a}${hhmm(t)}  nothing usable this minute (no wind, or no METAR): still showing ${hhmm(last.obs)}${C.x}`;
  if (w.obs === shownObs) return `${C.d}${hhmm(t)}  the same report as before (${hhmm(w.obs)}), ${Math.floor((t - w.obs) / 60)} min old${C.x}`;
  shownObs = w.obs;
  return line(w, a);
}

function block(title, w, a, colour) {
  return [`${colour}${title}${C.x}  ${C.d}observed ${hhmm(w.obs)}, ${Math.max(0, Math.floor((Date.now() / 1000 - w.obs) / 60))} min ago${C.x}`,
    `  Wind   ${windText(w)}`, `  Vis    ${visText(w)}${w.weather ? '  ' + w.weather : ''}`, `  Cloud  ${cloudText(w)}`,
    `  Temp   ${tempText(w)}     ${qnhText(w)}   ${w.cat}`, `  Rwy    ${favourite(w, a)}`, `  ${C.b}${w.raw}${C.x}`].join('\n');
}

async function main() {
  const args = process.argv.slice(2);
  const opt = k => { const i = args.indexOf(k); return i < 0 ? null : args.splice(i, 2)[1]; };
  const flag = k => { const i = args.indexOf(k); if (i >= 0) args.splice(i, 1); return i >= 0; };
  const file = opt('--file'), watch = flag('--watch'), save = flag('--save');
  const a = findAirport(args[0] ?? '5B2');
  if (!a) { console.error(`Unknown airport: ${args[0]}`); process.exit(1); }
  const url = awosUrl(a.code);
  if (!url && !file) { console.error(`${a.code}: no AWOS feed known (add it to AWOS_SITES, here and in radar/main/awos.c)`); process.exit(1); }

  if (file) {                                         /* offline: a reply per line, with the time it came */
    let last = null;
    for (const l of readFileSync(file, 'utf8').split('\n').filter(Boolean)) {
      const r = JSON.parse(l);
      if (r.note) { console.log(`${C.d}${r.note}${C.x}`); continue; }
      const w = typeof r.reply === 'string' ? parseAwos(r.reply, r.t) : null;
      if (w) last = w;
      console.log(say(w, last, r.t, a));
    }
    return;
  }

  if (!watch) {
    const w = parseAwos(await ask(url), Date.now() / 1000);
    console.log(`${a.code}  ${a.name}`);
    if (w) console.log(block(`${a.code}'s own AWOS`, w, a, C.g));
    else console.log(`${C.a}The AWOS sent nothing usable this minute (no wind, or no METAR): try again in a minute${C.x}`);
    const near = await fetchWeather(a);
    if (near) {
      const r = near.report;
      console.log(block(near.dist > 0 ? `For comparison: ${r.station}, ${Math.round(near.dist)} nm away (Lesson 23's stand-in)` : `aviationweather.gov's ${r.station}`, r, a, C.a));
      if (r.taf) console.log(`  ${C.d}TAF (${r.station}'s: an AWOS makes no forecast)${C.x}\n  ${C.b}${r.taf}${C.x}`);
    }
    console.log(`${C.d}Data: online.saiawos.com (the AWOS), aviationweather.gov (NOAA). For interest: not a briefing.${C.x}`);
    return;
  }

  console.log(`${a.code} AWOS, once a minute (Ctrl+C to stop)\n${C.d}Time    Wind          Vis     Cloud                    Temp            Pressure        Favoured runway${C.x}`);
  let last = null;
  for (;;) {
    const t = Date.now() / 1000;
    try {
      const text = await ask(url);
      if (save) {
        mkdirSync(join(HERE, 'captures'), { recursive: true });
        appendFileSync(join(HERE, 'captures', `awos-${a.code}-${new Date().toISOString().slice(0, 10)}.jsonl`), JSON.stringify({ t: Math.floor(t), reply: text }) + '\n');
      }
      const w = parseAwos(text, t);
      if (w) last = w;
      console.log(say(w, last, t, a));
    } catch (e) {
      console.log(`${C.a}${hhmm(t)}  ${e.message}: trying again in a minute${C.x}`);
    }
    await new Promise(r => setTimeout(r, AWOS_EVERY_S * 1000));
  }
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  main().catch(e => { console.error(e.message); process.exit(1); });
}
