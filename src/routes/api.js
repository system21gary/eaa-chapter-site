import express from 'express';
import * as ApiKeys from '../models/api-keys.js';
import * as Flyins from '../models/flyins.js';
import { checkList } from '../lib/flyin-import.js';
import { toLocalDateInput, toLocalInput } from '../lib/localtime.js';
import { absoluteUrl } from '../middleware/base-path.js';
import { apiLimiter } from '../middleware/rate-limit.js';
import { audit } from '../lib/audit.js';

/**
 * The site's JSON API, for programs rather than people: today an editor's own
 * AI assistant posting fly-ins it found. Documented for whoever sets that up at
 * Admin → API keys (src/views/admin/api-keys.njk), and in docs/api.md.
 *
 *   GET    /api/fly-ins            what is on the Fly-outs calendar (to skip duplicates)
 *   GET    /api/fly-ins/:id        one of them
 *   POST   /api/fly-ins            add one (JSON); checked exactly as an imported list is
 *   DELETE /api/fly-ins/:id        take back one this key added
 *
 * Mounted before sessions and CSRF: it is authenticated by an API key in a
 * header, never by a cookie, so a browser cannot be tricked into using it.
 * Events posted here are "Found online" (source 'list') with no member as
 * their creator; the key's name is shown to editors only.
 */

const router = express.Router();
router.use(apiLimiter);

const json = (res, status, body) => res.status(status).json(body);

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
  const from = isoDay(req.query.from) ?? toLocalDateInput(new Date().toISOString());
  const to = isoDay(req.query.to) ?? toLocalDateInput(new Date(Date.now() + 366 * DAY).toISOString());
  if (req.query.from && !isoDay(req.query.from)) return json(res, 400, { error: 'from must be a date like 2027-06-12.' });
  if (req.query.to && !isoDay(req.query.to)) return json(res, 400, { error: 'to must be a date like 2027-06-12.' });
  // A day either side, so an event at the edge in chapter time is not missed.
  const rows = Flyins.listForApi(new Date(Date.parse(`${from}T00:00:00Z`) - DAY).toISOString(), new Date(Date.parse(`${to}T00:00:00Z`) + 2 * DAY).toISOString())
    .map((e) => present(e, req.apiKey.id))
    .filter((e) => e.date >= from && e.date <= to);
  return json(res, 200, { from, to, count: rows.length, events: rows });
});

router.get('/fly-ins/:id(\\d+)', (req, res) => {
  const e = Flyins.getEvent(req.params.id);
  if (!e) return json(res, 404, { error: 'No fly-out with that id.' });
  return json(res, 200, present(e, req.apiKey.id));
});

/* ------------------------------------------------------------------- POST */

const FIELDS = ['title', 'date', 'time', 'end_date', 'airport', 'airport_name', 'town', 'state', 'link', 'details', 'notes', 'event_type'];

router.post('/fly-ins', (req, res) => {
  if (!req.is('application/json')) return json(res, 415, { error: 'Send JSON, with Content-Type: application/json.' });
  const body = req.body;
  if (!body || typeof body !== 'object' || Array.isArray(body)) {
    return json(res, 400, { error: 'Send one fly-in as a JSON object. To add several, send one request each.' });
  }
  const text = (v) => (v == null ? '' : typeof v === 'string' || typeof v === 'number' ? String(v) : null);
  const errors = {};
  const item = { line: 1 };
  for (const f of FIELDS) {
    const v = text(body[f]);
    if (v === null) errors[f] = 'Must be text.';
    else item[f === 'notes' ? 'details' : f] = item[f === 'notes' ? 'details' : f] || v;
  }
  for (const [f, label] of [['title', 'A title'], ['date', 'A date (YYYY-MM-DD)'], ['link', 'A link to where the event was found']]) {
    if (!errors[f] && !String(item[f] ?? '').trim()) errors[f] = `${label} is needed.`;
  }
  if (!errors.link && item.link && !/^https?:\/\//i.test(String(item.link).trim())) errors.link = 'Must be a web address starting http:// or https://.';
  if (Object.keys(errors).length) return json(res, 422, { status: 'invalid', error: Object.values(errors).join(' '), errors });

  const [r] = checkList({ format: 'csv', items: [item] });
  const detail = `${req.apiKey.name}: ${r.fields.title ?? item.title}`;

  if (r.status === 'skip' && r.existingId) {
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
