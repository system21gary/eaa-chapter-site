import fs from 'node:fs';
import config from '../config.js';
import { milesBetween } from './geo.js';
import { airportByCode } from './flyin-places.js';

/**
 * Links to aviation weather (METARs and TAFs on aviationweather.gov, the
 * National Weather Service's Aviation Weather Center) for a fly-out.
 *
 * Many fly-in fields have no weather station, so the link covers:
 *   - departure: the reporting station nearest 4B0 (Albany, KALB);
 *   - destination: the field's own station when it has one, otherwise the
 *     nearest reporting stations (up to NEAR_COUNT within NEAR_MILES).
 * No request is made to aviationweather.gov by the site: the station list is
 * a table built by scripts/build-wx-stations.mjs; the browser follows the link.
 *
 * Separately, the field's own AWOS or ASOS, with its frequency and phone
 * number, from the FAA's airport database (scripts/build-awos.mjs). Many
 * fly-in fields have one whose readings never reach aviationweather.gov
 * (5B2's AWOS-3 is radio and phone only), so pilots need those.
 */

const NEAR_MILES = 40;
const NEAR_COUNT = 2;

const { stations } = JSON.parse(fs.readFileSync(new URL('../reference/wx-stations.json', import.meta.url), 'utf8'));
const awos = new Map(JSON.parse(fs.readFileSync(new URL('../reference/awos.json', import.meta.url), 'utf8')).stations.map((a) => [a.id, a]));
const HOME = { lat: config.site.airport.latitude, lon: config.site.airport.longitude };

function nearest(point, { limit = NEAR_COUNT, within = NEAR_MILES, except = new Set() } = {}) {
  return stations
    .filter((s) => !except.has(s.i))
    .map((s) => ({ s, miles: milesBetween(point, { lat: s.la, lon: s.lo }) }))
    .filter((x) => x.miles <= within)
    .sort((a, b) => a.miles - b.miles)
    .slice(0, limit);
}

const DEPARTURE = nearest(HOME, { limit: 1, within: 60 })[0] ?? null;

const view = ({ s, miles }, role) => ({ id: s.i, name: s.n, miles: Math.round(miles), taf: Boolean(s.t), role });

/** The aviationweather.gov page for these stations: METARs, with TAFs where published. */
export function metarTafUrl(ids) {
  const list = [...new Set(ids)].filter((id) => /^[A-Z0-9]{3,4}$/.test(id));
  if (!list.length) return null;
  return `https://aviationweather.gov/data/metar/?ids=${list.join(',')}&taf=1`;
}

/**
 * Weather for a fly-out to `airportCode` (any identifier the airport table
 * knows, e.g. KSCH, SCH, 5B2). Returns { url, departure, destination: [],
 * field } where `field` is the on-field AWOS/ASOS ({ type, freq, phone,
 * online }) or null; null overall when nothing at all is known.
 */
export function weatherFor(airportCode) {
  const code = String(airportCode ?? '').trim().toUpperCase();
  if (!code) return null;
  const airport = airportByCode(code);
  const codes = new Set([code, ...(airport?.codes ?? [])]);
  let destination = [];
  const own = stations.find((s) => codes.has(s.i) || (s.f && codes.has(s.f)));
  if (own) destination = [{ s: own, miles: 0 }];
  else if (airport?.lat != null) destination = nearest({ lat: airport.lat, lon: airport.lon });
  // The field's own AWOS/ASOS (FAA ids have no K: 5B2, SCH).
  const fieldWx = [...codes].map((c) => awos.get(c) ?? awos.get(c.replace(/^K(?=[A-Z0-9]{3}$)/, ''))).find(Boolean) ?? null;
  const field = fieldWx ? { type: fieldWx.type, freq: fieldWx.freq, phone: fieldWx.phone, online: Boolean(own) } : null;
  if (!destination.length && !field) return null;
  const dest = destination.map((x) => ({ ...view(x, 'destination'), onField: x.miles === 0 }));
  const dep = DEPARTURE && !dest.some((d) => d.id === DEPARTURE.s.i) ? view(DEPARTURE, 'departure') : null;
  return {
    url: dest.length ? metarTafUrl([...(dep ? [dep.id] : []), ...dest.map((d) => d.id)]) : null,
    departure: dep,
    destination: dest,
    field,
  };
}
