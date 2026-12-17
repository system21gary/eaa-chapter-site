/**
 * Builds src/reference/wx-stations.json: the weather stations near the chapter
 * that publish METARs (and which also publish TAFs), so a fly-out can link to
 * the weather at its airport, or at the nearest airports that report it when
 * the field itself does not (many fly-in fields have no weather station).
 *
 * Source: aviationweather.gov's station list (US Government, public domain):
 *   curl -o /tmp/stations.json.gz https://aviationweather.gov/data/cache/stations.cache.json.gz
 *   node scripts/build-wx-stations.mjs /tmp/stations.json.gz
 *
 * Keeps stations with an ICAO identifier that report METARs, within RING_MI
 * statute miles of the chapter (wider than the fly-out limit, so a station
 * just beyond a far event is still found). Re-run it once a year or so.
 */
import fs from 'node:fs';
import zlib from 'node:zlib';
import config from '../src/config.js';
import { milesBetween } from '../src/lib/geo.js';

const RING_MI = 450;
const file = process.argv[2];
if (!file) {
  console.error('Usage: node scripts/build-wx-stations.mjs path/to/stations.cache.json.gz');
  process.exit(1);
}
const raw = fs.readFileSync(file);
const text = raw[0] === 0x1f && raw[1] === 0x8b ? zlib.gunzipSync(raw).toString('utf8') : raw.toString('utf8');
const home = { lat: config.site.airport.latitude, lon: config.site.airport.longitude };

const out = [];
for (const s of JSON.parse(text)) {
  const types = s.siteType ?? [];
  if (!s.icaoId || !/^[A-Z0-9]{4}$/.test(s.icaoId) || !types.includes('METAR')) continue;
  if (typeof s.lat !== 'number' || typeof s.lon !== 'number') continue;
  if (milesBetween(home, { lat: s.lat, lon: s.lon }) > RING_MI) continue;
  out.push({ i: s.icaoId, f: s.faaId || null, n: String(s.site || '').trim(), la: +s.lat.toFixed(4), lo: +s.lon.toFixed(4), t: types.includes('TAF') ? 1 : 0 });
}
out.sort((a, b) => a.i.localeCompare(b.i));
const dest = new URL('../src/reference/wx-stations.json', import.meta.url);
fs.writeFileSync(dest, JSON.stringify({ source: 'aviationweather.gov stations cache', built: new Date().toISOString().slice(0, 10), ringMiles: RING_MI, stations: out }));
console.log(`${out.length} stations (${out.filter((s) => s.t).length} with TAFs) written to src/reference/wx-stations.json`);
