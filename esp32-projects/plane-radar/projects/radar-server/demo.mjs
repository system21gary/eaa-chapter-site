/* radar-server/demo.mjs: a pretend day of history, to try the pages before the radar sends anything.
 * Yesterday at EGBB: aircraft flying their tracks, movements every hour, and a gap at noon (the radar
 * "off" for 15 minutes). Writes data/demo.sqlite only; then: node server.mjs --demo */
import { readFileSync, rmSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { openDb, validate, store } from './db.mjs';
const base = JSON.parse(readFileSync(new URL('./fixtures/egbb-picture.json', import.meta.url), 'utf8'));
const file = fileURLToPath(new URL('./data/demo.sqlite', import.meta.url));
rmSync(file, { force: true });
const db = openDb(file), D2R = Math.PI / 180;
const y = new Date(); y.setDate(y.getDate() - 1); y.setHours(0, 0, 0, 0); const day0 = y.getTime() / 1000;
const airlines = { EZY: 'easyJet', RYR: 'Ryanair', TOM: 'TUI Airways', KLM: 'KLM Royal Dutch Airlines', BAW: 'British Airways', SHT: 'British Airways Shuttle', EXS: 'Jet2.com', LOG: 'Loganair' };
for (let t = day0 + 5 * 3600; t < day0 + 23 * 3600; t += 10) {
  if (t >= day0 + 12 * 3600 && t < day0 + 12 * 3600 + 900) continue;          /* the radar was off for 15 minutes */
  const p = JSON.parse(JSON.stringify(base)); p.now = t; p.fix_age = 1500; p.log = [];
  p.ac.forEach((a, i) => { const b = base.ac[i]; const s = (t + i * 137) % 1500; const nm = a.gnd ? 0 : b.gs * s / 3600;
    a.lat = b.lat + nm * Math.cos(b.trk * D2R) / 60 - b.gs * 750 / 3600 * Math.cos(b.trk * D2R) / 60;
    a.lon = b.lon + (nm - b.gs * 750 / 3600) * Math.sin(b.trk * D2R) / (60 * Math.cos(b.lat * D2R));
    a.airline = airlines[a.cs.slice(0, 3)] || ''; a.age = (i % 5) * 0.4; });
  const h = Math.floor((t - day0) / 3600), m = ((t - day0) % 3600);
  const n = [0, 1, 1, 2, 3, 4, 6, 7, 6, 5, 5, 6, 5, 6, 6, 7, 8, 7, 6, 5, 4, 3, 2, 1][h];
  for (let k = 0; k < n; k++) if (m === Math.floor(3600 / (n + 1)) * (k + 1) - (Math.floor(3600 / (n + 1)) * (k + 1)) % 10) {
    const cs = ['EZY', 'RYR', 'TOM', 'KLM', 'BAW', 'EXS', 'LOG'][(h + k) % 7] + (100 + h * 7 + k), arr = (h + k) % 2 === 0;
    p.log.push({ t, arr, inf: arr && k % 4 === 3, cs, tail: 'G-' + 'ABCDEFGH'[k] + 'XYZ', type: ['A320', 'B738', 'E190', 'A319'][k % 4], other: ['LEMG', 'EHAM', 'LPFR', 'EIDW'][(h + k) % 4], field: 'EGBB' });
  }
  store(db, validate(p));
}
db.close(); console.log(`A pretend day is in ${file}. Now: node server.mjs --demo`);
