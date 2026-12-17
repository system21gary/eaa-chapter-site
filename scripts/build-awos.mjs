/**
 * Builds src/reference/awos.json: the automated weather stations (AWOS, ASOS)
 * near the chapter with their frequency and phone number, from the FAA's
 * airport database (NASR, public domain, a new cycle every 28 days). Many
 * fly-in fields have an AWOS whose readings never reach aviationweather.gov
 * (5B2 Saratoga, for one): pilots hear it on the radio or by phone, so the
 * fly-out page shows those as well as the online link.
 *
 * Source: the current cycle's AWOS and FRQ CSV files, listed at
 *   https://www.faa.gov/air_traffic/flight_info/aeronav/aero_data/NASR_Subscription/
 *   e.g. https://nfdc.faa.gov/webContent/28DaySub/extra/26_Nov_2026_AWOS_CSV.zip
 *        https://nfdc.faa.gov/webContent/28DaySub/extra/26_Nov_2026_FRQ_CSV.zip
 * Unzip both, then:
 *   node scripts/build-awos.mjs path/to/AWOS.csv path/to/FRQ.csv
 * Re-run once a year or so; these change slowly. Always check the Chart
 * Supplement before flight.
 */
import fs from 'node:fs';
import config from '../src/config.js';
import { milesBetween } from '../src/lib/geo.js';
import { parseDelimited } from '../src/lib/csv.js';

const RING_MI = 450;
const [awosFile, frqFile] = process.argv.slice(2);
if (!awosFile || !frqFile) {
  console.error('Usage: node scripts/build-awos.mjs path/to/AWOS.csv path/to/FRQ.csv');
  process.exit(1);
}
const table = (file) => {
  const [head, ...rows] = parseDelimited(fs.readFileSync(file, 'utf8').replace(/^﻿/, ''));
  return rows.filter((r) => r.length > 1).map((r) => Object.fromEntries(head.map((h, i) => [h, r[i]])));
};
const home = { lat: config.site.airport.latitude, lon: config.site.airport.longitude };

// Frequencies: FRQ rows of type ASOS_AWOS, keyed by the station id.
const freq = new Map();
for (const r of table(frqFile)) {
  if (r.FACILITY_TYPE !== 'ASOS_AWOS' || !r.FREQ) continue;
  if (!freq.has(r.FACILITY)) freq.set(r.FACILITY, r.FREQ);
}

let effective = null;
const out = [];
for (const r of table(awosFile)) {
  const lat = Number(r.LAT_DECIMAL);
  const lon = Number(r.LONG_DECIMAL);
  if (!r.ASOS_AWOS_ID || !Number.isFinite(lat) || !Number.isFinite(lon)) continue;
  if (milesBetween(home, { lat, lon }) > RING_MI) continue;
  effective ??= r.EFF_DATE;
  out.push({
    id: r.ASOS_AWOS_ID,
    type: r.ASOS_AWOS_TYPE || null,
    freq: freq.get(r.ASOS_AWOS_ID) ?? null,
    phone: r.PHONE_NO || null,
    town: r.CITY || null,
    state: r.STATE_CODE || null,
  });
}
out.sort((a, b) => a.id.localeCompare(b.id));
const dest = new URL('../src/reference/awos.json', import.meta.url);
fs.writeFileSync(dest, JSON.stringify({ source: 'FAA NASR (AWOS, FRQ)', effective, ringMiles: RING_MI, stations: out }));
console.log(`${out.length} stations (${out.filter((s) => s.freq).length} with a frequency, ${out.filter((s) => s.phone).length} with a phone) written to src/reference/awos.json, NASR cycle ${effective}`);
