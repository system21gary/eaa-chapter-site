import express from 'express';
import * as ApiKeys from '../models/api-keys.js';
import * as Flyins from '../models/flyins.js';
import { checkList } from '../lib/flyin-import.js';
import { airportByCode, radiusMiles } from '../lib/flyin-places.js';
import { openApi } from '../lib/api-openapi.js';
import { toLocalDateInput, toLocalInput } from '../lib/localtime.js';
import { absoluteUrl } from '../middleware/base-path.js';
import { apiLimiter } from '../middleware/rate-limit.js';
import { audit } from '../lib/audit.js';
import newsletterApi from './api-newsletter.js';

/**
 * The site's JSON API, for programs rather than people: today an editor's own
 * AI assistant posting fly-ins it found. Documented for whoever sets that up at
 * Admin → API keys (src/views/admin/api-keys.njk), and in docs/api.md.
 *
 *   GET    /api/openapi.json       this API described as OpenAPI 3.1 (no key needed)
 *   GET    /api/fly-ins            what is on the Fly-outs calendar (to skip duplicates);
 *                                  ?from, ?to, ?airport
 *   GET    /api/fly-ins/check      where an airport is, how far, within the limit? (+ ?date)
 *   GET    /api/fly-ins/:id        one of them
 *   POST   /api/fly-ins            add one (JSON); checked exactly as an imported list is
 *   PATCH  /api/fly-ins/:id        change one this key added, checked again; also how a
 *                                  held (unplaced) one is placed
 *   DELETE /api/fly-ins/:id        take back one this key added
 *   /api/newsletter...             the monthly newsletter: see api-newsletter.js
 *
 * The distance limit is config.flyins.radiusMiles (FLYIN_RADIUS_MILES, 230 by
 * default), read once when the server starts.
 *
 * Mounted before sessions and CSRF: it is authenticated by an API key in a
 * header, never by a cookie, so a browser cannot be tricked into using it.
 * Events posted here are "Found online" (source 'list') with no member as
 * their creator; the key's name is shown to editors only.
 */

const router = express.Router();
router.use(apiLimiter);

const json = (res, status, body) => res.status(status).json(body);

// The description of the API is public (it holds no data), so programs can
// fetch it before they have a key.
router.get('/openapi.json', (req, res) => json(res, 200, openApi({ server: absoluteUrl('/api'), limit: radiusMiles() })));

/** Authorization: Bearer <key>, or X-API-Key: <key>. */
function requireKey(req, res, next) {
  const auth = req.get('authorization') ?? '';
  const presented = /^Bearer\s+/i.test(auth) ? auth.replace(/^Bearer\s+/i, '') : req.get('x-api-key');
  const key = presented ? ApiKeys.findByKey(presented) : null;
  if (!key) {
    res.setHeader('WWW-Authenticate', 'Bearer realm="eaa1699"');
    return json(res, 401, { error: presented ? 'That API key is not valid, or has been revoked.' : 'Send your API key in an Authorization: Bearer header.' });
  }
  req.apiKey = key;
  return next();
}
router.use(requireKey);

/** Each key has one purpose, chosen when it was made. */
const requireScope = (scope) => (req, res, next) =>
  req.apiKey.scope === scope ? next() : json(res, 403, { error: `This key is not for the ${scope === 'newsletter' ? 'newsletter' : 'fly-ins calendar'}. Make one that is, on the API keys page.` });
router.use('/fly-ins', requireScope('fly-ins'));
router.use('/newsletter', requireScope('newsletter'), newsletterApi);

const DAY = 86_400_000;
const isoDay = (v) => (/^\d{4}-\d{2}-\d{2}$/.test(String(v ?? '')) ? String(v) : null);

function present(e, keyId) {
  const [date, time] = toLocalInput(e.starts_at).split('T');
  return {
    id: e.id,
    title: e.title,
    date,
    time: e.all_day ? null : time,
    end_date: e.ends_at ? toLocalDateInput(e.ends_at) : null,
    airport: e.airport,
    location: e.location,
    distance_mi: e.distance_mi,
    link: e.url,
    details: e.details,
    source: { member: 'member_trip', feed: 'calendar_feed', list: 'found_online' }[e.source] ?? e.source,
    added_by_this_key: e.api_key_id === keyId,
    hidden: Boolean(e.hidden),
    page_url: absoluteUrl(`/members/flyins/${e.id}`),
  };
}

/* -------------------------------------------------------------------- GET */

router.get('/fly-ins', (req, res) => {
  const airport = String(req.query.airport ?? '').trim().toUpperCase() || null;
  const from = isoDay(req.query.from) ?? toLocalDateInput(new Date().toISOString());
  const to = isoDay(req.query.to) ?? toLocalDateInput(new Date(Date.now() + 366 * DAY).toISOString());
  if (req.query.from && !isoDay(req.query.from)) return json(res, 400, { error: 'from must be a date like 2027-06-12.' });
  if (req.query.to && !isoDay(req.query.to)) return json(res, 400, { error: 'to must be a date like 2027-06-12.' });
  // A day either side, so an event at the edge in chapter time is not missed.
  const rows = Flyins.listForApi(new Date(Date.parse(`${from}T00:00:00Z`) - DAY).toISOString(), new Date(Date.parse(`${to}T00:00:00Z`) + 2 * DAY).toISOString())
    .map((e) => present(e, req.apiKey.id))
    .filter((e) => e.date >= from && e.date <= to)
    .filter((e) => !airport || String(e.airport ?? '').toUpperCase() === airport);
  return json(res, 200, { from, to, ...(airport ? { airport } : {}), count: rows.length, events: rows });
});

/**
 * Read-only pre-flight: the site's own place and distance for an airport, and
 * with ?date= whether something is already on the calendar there that day.
 * Registered before /fly-ins/:id (which only takes digits anyway).
 */
router.get('/fly-ins/check', (req, res) => {
  const code = String(req.query.airport ?? '').trim().toUpperCase();
  if (!code) return json(res, 422, { status: 'invalid', error: 'Give an airport identifier: ?airport=KLNS.' });
  if (req.query.date && !isoDay(req.query.date)) return json(res, 422, { status: 'invalid', error: 'date must be a date like 2027-06-12.' });
  const a = airportByCode(code);
  if (!a) return json(res, 422, { status: 'invalid', error: 'Unknown airport' });
  const limit = radiusMiles();
  const out = {
    airport: code,
    airport_name: a.name,
    town: a.town,
    state: a.state,
    distance_mi: a.miles,
    limit_mi: limit,
    within_limit: a.miles <= limit,
  };
  if (req.query.date) {
    const date = String(req.query.date);
    const codes = new Set(a.codes);
    const hit = Flyins.startingBetween(new Date(Date.parse(`${date}T00:00:00Z`) - DAY).toISOString(), new Date(Date.parse(`${date}T00:00:00Z`) + 2 * DAY).toISOString())
      .find((e) => e.airport && codes.has(String(e.airport).toUpperCase()) && toLocalDateInput(e.starts_at) === date);
    out.duplicate = hit ? { exists: true, id: hit.id } : { exists: false };
  }
  return json(res, 200, out);
});

router.get('/fly-ins/:id(\\d+)', (req, res) => {
  const e = Flyins.getEvent(req.params.id);
  if (!e) return json(res, 404, { error: 'No fly-out with that id.' });
  return json(res, 200, present(e, req.apiKey.id));
});

/* ------------------------------------------------------------------- POST */

const FIELDS = ['title', 'date', 'time', 'end_date', 'airport', 'airport_name', 'town', 'state', 'link', 'details', 'notes', 'event_type'];

const text = (v) => (v == null ? '' : typeof v === 'string' || typeof v === 'number' ? String(v) : null);

/** A JSON body, or the reason it cannot be used. */
function bodyProblem(req) {
  if (!req.is('application/json')) return [415, 'Send JSON, with Content-Type: application/json.'];
  const body = req.body;
  if (!body || typeof body !== 'object' || Array.isArray(body)) return [400, 'Send one fly-in as a JSON object. To add several, send one request each.'];
  return null;
}

/** Fields as the import checker takes them, from `body` laid over `base`; errors per field. */
function readItem(body, base = {}) {
  const errors = {};
  const item = { line: 1, ...base };
  for (const f of FIELDS) {
    if (!(f in body)) continue;
    const v = text(body[f]);
    const to = f === 'notes' ? 'details' : f;
    if (v === null) errors[f] = 'Must be text.';
    else if (f === 'notes' && 'details' in body) continue; // details wins
    else item[to] = v;
  }
  for (const [f, label] of [['title', 'A title'], ['date', 'A date (YYYY-MM-DD)'], ['link', 'A link to where the event was found']]) {
    if (!errors[f] && !String(item[f] ?? '').trim()) errors[f] = `${label} is needed.`;
  }
  if (!errors.link && item.link && !/^https?:\/\//i.test(String(item.link).trim())) errors.link = 'Must be a web address starting http:// or https://.';
  return { item, errors };
}

const invalid = (res, errors) => json(res, 422, { status: 'invalid', error: Object.values(errors).join(' '), errors });

router.post('/fly-ins', (req, res) => {
  const problem = bodyProblem(req);
  if (problem) return json(res, problem[0], { error: problem[1] });
  const { item, errors } = readItem(req.body);
  if (Object.keys(errors).length) return invalid(res, errors);

  const [r] = checkList({ format: 'csv', items: [item] });
  const detail = `${req.apiKey.name}: ${r.fields.title ?? item.title}`;

  if (r.code === 'duplicate') {
    return json(res, 200, { status: 'duplicate', id: r.existingId, message: r.reason, page_url: absoluteUrl(`/members/flyins/${r.existingId}`) });
  }
  if (r.status === 'skip') {
    audit(req, 'api.flyin.rejected', { detail: `${detail} (${r.reason})` });
    return json(res, 422, { status: 'rejected', error: r.reason });
  }
  const held = r.status === 'check';
  const id = Flyins.createListEvent(r.fields, null, { apiKeyId: req.apiKey.id, held });
  audit(req, held ? 'api.flyin.held' : 'api.flyin.added', { entity: 'flyin', entityId: id, detail });
  const out = {
    status: held ? 'held' : 'added',
    id,
    airport: r.fields.airport,
    distance_mi: r.fields.distance_mi,
    page_url: absoluteUrl(`/members/flyins/${id}`),
    warnings: r.warnings,
  };
  if (held) out.message = `${r.reason} It is held, hidden, for an editor to check.`;
  res.setHeader('Location', out.page_url);
  return json(res, held ? 202 : 201, out);
});

/* ------------------------------------------------------------------ PATCH */

const PLACE_FIELDS = ['airport', 'airport_name', 'town', 'state'];

/**
 * Changes an event this key added. Fields left out keep their stored value;
 * null clears an optional one. The result is checked as a POST is; on any
 * failure (invalid, past, duplicate, too far) nothing is changed. If the place
 * fields are touched, or the event is held as unplaced, the place and distance
 * are worked out again: placed and within the limit releases a held event;
 * not placeable saves the edit and holds it (202).
 */
router.patch('/fly-ins/:id(\\d+)', (req, res) => {
  const problem = bodyProblem(req);
  if (problem) return json(res, problem[0], { error: problem[1] });
  const e = Flyins.getEvent(req.params.id);
  if (!e) return json(res, 404, { error: 'No fly-out with that id.' });
  if (e.api_key_id !== req.apiKey.id) return json(res, 403, { error: 'A key can only change fly-ins it added.' });

  const body = req.body;
  const was = present(e, req.apiKey.id);
  // The stored location is one line ("Airport name, Town, ST"); it stands in
  // for the town unless any of the place fields are sent, in which case the
  // location is made from those alone.
  const placeTouched = PLACE_FIELDS.some((f) => f in body);
  const base = {
    title: was.title,
    date: was.date,
    time: was.time ?? '',
    end_date: was.end_date ?? '',
    airport: placeTouched ? '' : (e.airport ?? ''),
    town: placeTouched ? '' : (e.location ?? ''),
    link: was.link ?? '',
    details: was.details ?? '',
  };
  if (placeTouched && !('airport' in body)) base.airport = e.airport ?? '';
  const { item, errors } = readItem(body, base);
  if (Object.keys(errors).length) return invalid(res, errors);

  const heldNow = Boolean(e.hidden) && e.hide_reason === 'unplaced';
  const replace = placeTouched || heldNow;
  const [r] = checkList({ format: 'csv', items: [item] }, {
    excludeId: e.id,
    fixedPlace: replace ? null : { airport: e.airport, miles: e.distance_mi },
  });
  const detail = `${req.apiKey.name}: ${r.fields.title ?? item.title}`;

  if (r.code === 'duplicate') {
    return json(res, 200, { status: 'duplicate', id: r.existingId, message: r.reason, page_url: absoluteUrl(`/members/flyins/${r.existingId}`) });
  }
  if (r.status === 'skip') {
    const status = r.code === 'far' ? 'rejected' : 'invalid';
    audit(req, 'api.flyin.patch_refused', { entity: 'flyin', entityId: e.id, detail: `${detail} (${r.reason})` });
    return json(res, 422, { status, error: r.reason });
  }
  Flyins.updateEvent(e.id, r.fields);
  const hold = r.status === 'check';
  if (hold) Flyins.setUnplaced(e.id, true);
  else if (heldNow) Flyins.setUnplaced(e.id, false);
  audit(req, hold ? 'api.flyin.held' : 'api.flyin.updated', { entity: 'flyin', entityId: e.id, detail });
  const event = present(Flyins.getEvent(e.id), req.apiKey.id);
  if (hold) {
    return json(res, 202, { status: 'held', id: e.id, message: `${r.reason} The change is saved; it is held, hidden, for an editor to check.`, page_url: event.page_url, event });
  }
  return json(res, 200, { status: 'updated', id: e.id, page_url: event.page_url, warnings: r.warnings, event });
});

/* ----------------------------------------------------------------- DELETE */

router.delete('/fly-ins/:id(\\d+)', (req, res) => {
  const e = Flyins.getEvent(req.params.id);
  if (!e) return json(res, 404, { error: 'No fly-out with that id.' });
  if (e.api_key_id !== req.apiKey.id) return json(res, 403, { error: 'A key can only take back fly-ins it added.' });
  Flyins.deleteEvent(e.id);
  audit(req, 'api.flyin.deleted', { entity: 'flyin', entityId: e.id, detail: `${req.apiKey.name}: ${e.title}` });
  return res.status(204).end();
});

router.use((req, res) => json(res, 404, { error: 'No such API endpoint. See the API page under Admin.' }));

export default router;

/** JSON errors for /api: bad JSON, a body too large, rate limits, anything thrown. */
export function apiErrors(err, req, res, next) {
  if (res.headersSent) return next(err);
  let status = err.status || err.statusCode || 500;
  let message = err.message;
  if (err.type === 'entity.parse.failed') message = 'The body is not valid JSON.';
  if (err.type === 'entity.too.large') message = 'The body is too large.';
  if (status >= 500) {
    console.error('[api]', err);
    message = 'Something went wrong on the server.';
    status = 500;
  }
  return res.status(status).json({ error: message });
}
