/**
 * Builds src/reference/airports.json, the airport table the fly-in collector uses to
 * place events and measure how far they are from 4B0.
 *
 * Source: OurAirports (public domain), https://ourairports.com/data/
 *   curl -o /tmp/oa/airports.csv https://davidmegginson.github.io/ourairports-data/airports.csv
 *   node scripts/build-airports.mjs /tmp/oa/airports.csv
 *
 * Keeps open airports and seaplane bases (no heliports, balloonports or closed
 * fields) within RING_MI statute miles of the chapter. That ring is wider than
 * the calendar's limit on purpose, so an event just outside the limit is
 * recognised as too far rather than as somewhere unknown. Re-run it once a
 * year or so; airports change slowly.
 */
import fs from 'node:fs';
import path from 'node:path';
import config from '../src/config.js';
import { milesBetween } from '../src/lib/geo.js';

const RING_MI = 450;
const TYPES = new Set(['small_airport', 'medium_airport', 'large_airport', 'seaplane_base']);

const file = process.argv[2];
if (!file) {
  console.error('Usage: node scripts/build-airports.mjs path/to/airports.csv');
  process.exit(1);
}

function parseCsv(text) {
  const rows = [];
  let row = [];
  let field = '';
  let quoted = false;
  for (let i = 0; i < text.length; i++) {
    const ch = text[i];
    if (quoted) {
      if (ch === '"' && text[i + 1] === '"') { field += '"'; i++; }
      else if (ch === '"') quoted = false;
      else field += ch;
    } else if (ch === '"') quoted = true;
    else if (ch === ',') { row.push(field); field = ''; }
    else if (ch === '\n') { row.push(field); rows.push(row); row = []; field = ''; }
    else if (ch !== '\r') field += ch;
  }
  if (field || row.length) { row.push(field); rows.push(row); }
  return rows;
}

const [head, ...rows] = parseCsv(fs.readFileSync(file, 'utf8'));
const col = Object.fromEntries(head.map((h, i) => [h, i]));
const home = { lat: config.site.airport.latitude, lon: config.site.airport.longitude };

const out = [];
for (const r of rows) {
  if (!TYPES.has(r[col.type])) continue;
  if (!['US', 'CA'].includes(r[col.iso_country])) continue;
  const lat = Number(r[col.latitude_deg]);
  const lon = Number(r[col.longitude_deg]);
  if (!Number.isFinite(lat) || !Number.isFinite(lon)) continue;
  const mi = milesBetween(home, { lat, lon });
  if (mi > RING_MI) continue;
  const codes = [...new Set([r[col.local_code], r[col.gps_code], r[col.icao_code], r[col.ident], r[col.iata_code]].filter((c) => /^[A-Z0-9]{3,4}$/.test(c ?? '')))];
  if (!codes.length) continue;
  out.push({
    c: codes,
    n: r[col.name],
    t: r[col.municipality] || '',
    s: (r[col.iso_region] || '').split('-')[1] || '',
    la: Math.round(lat * 1e4) / 1e4,
    lo: Math.round(lon * 1e4) / 1e4,
  });
}
out.sort((a, b) => a.c[0].localeCompare(b.c[0]));
const target = path.join(path.dirname(new URL(import.meta.url).pathname), '..', 'src', 'reference', 'airports.json');
fs.writeFileSync(target, JSON.stringify({ source: 'OurAirports (public domain), https://ourairports.com/data/', built: new Date().toISOString().slice(0, 10), ringMiles: RING_MI, airports: out }));
console.log(`Wrote ${out.length} airports within ${RING_MI} miles to ${target}`);
