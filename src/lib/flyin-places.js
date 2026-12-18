import fs from 'node:fs';
import config from '../config.js';
import { milesBetween } from './geo.js';

/**
 * Where is a fly-in, and how far is it from 4B0?
 *
 * Calendar feeds give free text: a title, a LOCATION line, a description. This
 * looks, in order, for:
 *   1. an airport identifier: in brackets "(KSCH)", a K-code "KSCH", or an FAA
 *      code with a digit in it "4B0", "N66" (plain three-letter words are not
 *      trusted on their own: CAR is an airport)
 *   2. an airport's full name: "Schenectady County Airport"
 *   3. a town and state: "Scotia, NY" or "Scotia, New York", matched to a town
 *      with an airport
 *   4. a state or province with no airport in the table: certainly too far
 * against src/reference/airports.json (OurAirports, airports within 450 miles; see
 * scripts/build-airports.mjs). Returns null when it cannot tell.
 */

const data = JSON.parse(fs.readFileSync(new URL('../reference/airports.json', import.meta.url), 'utf8'));
const HOME = { lat: config.site.airport.latitude, lon: config.site.airport.longitude };

const byCode = new Map();
const ringStates = new Set();
const byTown = new Map();
const named = [];
for (const a of data.airports) {
  for (const c of a.c) if (!byCode.has(c)) byCode.set(c, a);
  if (a.s) ringStates.add(a.s);
  if (a.t && a.s) {
    // Several fields can share a town (Duanesburg: 3NY6, 4B1, 8NY5). Prefer the
    // one named after the town ("Duanesburg Airport"), else the first.
    const key = `${a.t.toLowerCase()}|${a.s}`;
    const had = byTown.get(key);
    const namedForTown = (x) => x.n.toLowerCase().includes(x.t.toLowerCase());
    if (!had || (!namedForTown(had) && namedForTown(a))) byTown.set(key, a);
  }
  if (a.n.length >= 10) named.push([a.n.toLowerCase(), a]);
}
named.sort((x, y) => y[0].length - x[0].length); // longest name first: "Albany International" before "Albany"

/** State and province names to their postal codes. */
const STATES = Object.fromEntries(
  'alabama AL|alaska AK|arizona AZ|arkansas AR|california CA|colorado CO|connecticut CT|delaware DE|district of columbia DC|florida FL|georgia GA|hawaii HI|idaho ID|illinois IL|indiana IN|iowa IA|kansas KS|kentucky KY|louisiana LA|maine ME|maryland MD|massachusetts MA|michigan MI|minnesota MN|mississippi MS|missouri MO|montana MT|nebraska NE|nevada NV|new hampshire NH|new jersey NJ|new mexico NM|new york NY|north carolina NC|north dakota ND|ohio OH|oklahoma OK|oregon OR|pennsylvania PA|rhode island RI|south carolina SC|south dakota SD|tennessee TN|texas TX|utah UT|vermont VT|virginia VA|washington WA|west virginia WV|wisconsin WI|wyoming WY|ontario ON|quebec QC|québec QC|new brunswick NB|nova scotia NS'
    .split('|')
    .map((p) => [p.slice(0, -3), p.slice(-2)])
);

const US_AND_CA = new Set('AL AK AZ AR CA CO CT DE DC FL GA HI ID IL IN IA KS KY LA ME MD MA MI MN MS MO MT NE NV NH NJ NM NY NC ND OH OK OR PA RI SC SD TN TX UT VT VA WA WV WI WY AB BC MB NB NL NS NT NU ON PE QC SK YT'.split(' '));

export const radiusMiles = () => config.flyins.radiusMiles;

function result(a, how) {
  const miles = Math.round(milesBetween(HOME, { lat: a.la, lon: a.lo }));
  return { code: a.c[0], codes: a.c, name: a.n, town: a.t, state: a.s, lat: a.la, lon: a.lo, miles, how };
}

/** The airport an identifier names, if it is one we know. */
export function airportByCode(code) {
  const a = byCode.get(String(code ?? '').trim().toUpperCase());
  return a ? result(a, 'identifier') : null;
}

export function locate({ airport = null, title = '', location = '', details = '' } = {}) {
  if (airport) {
    const a = airportByCode(airport);
    if (a) return a;
  }
  const text = `${title}\n${location ?? ''}\n${details ?? ''}`;

  // 1. Identifiers.
  for (const m of text.matchAll(/\(([A-Z0-9]{3,4})\)/g)) {
    if (byCode.has(m[1])) return result(byCode.get(m[1]), 'identifier');
  }
  for (const m of text.matchAll(/\b([A-Z0-9]{3,4})\b/g)) {
    const t = m[1];
    if ((/\d/.test(t) || /^K[A-Z]{3}$/.test(t)) && byCode.has(t)) return result(byCode.get(t), 'identifier');
  }

  // 2. Airport names, in the title or location only (descriptions mention other fields in passing).
  const where = `${title}\n${location ?? ''}`.toLowerCase();
  for (const [n, a] of named) {
    if (where.includes(n)) return result(a, 'airport name');
  }

  // 3. "Town, ST" or "Town, State": in the comma-separated location, or in a
  //    part of the title ("SC Breakfast Club - Greenville, SC", "Fly-in | Rome, NY").
  const groups = [
    String(location ?? '').split(/[,\n]/),
    ...String(title ?? '').split(/\s[-–—|@]\s|\n/).map((seg) => seg.split(/,|\.\s+(?=[A-Z]{2}\b)/)),
  ].map((g) => g.map((p) => p.trim()).filter(Boolean));
  const stateOf = (text, { upperOnly = false } = {}) => {
    const st = text.replace(/\s*\d{5}(-\d{4})?$/, '').trim();
    if (/^[A-Za-z]{2}$/.test(st)) return upperOnly && st !== st.toUpperCase() ? null : st.toUpperCase();
    return STATES[st.toLowerCase()] ?? null;
  };
  for (const parts of groups) {
    for (let i = 0; i + 1 < parts.length; i++) {
      const code = stateOf(parts[i + 1]);
      if (!code) continue;
      const a = byTown.get(`${parts[i].toLowerCase()}|${code}`);
      if (a) return result(a, 'town');
    }
  }

  // 4. A US state or province with no airport inside the 450-mile ring: certainly
  //    too far. In the title only after a comma ("Greenville, SC"), so a stray
  //    capitalised word is not taken for a state.
  for (const [g, parts] of groups.entries()) {
    for (const [i, p] of parts.entries()) {
      if (g > 0 && i === 0) continue;
      const code = stateOf(p, { upperOnly: true });
      if (code && US_AND_CA.has(code) && !ringStates.has(code)) return { code: null, name: null, town: null, state: code, miles: null, far: true, how: 'state' };
    }
  }
  return null;
}
