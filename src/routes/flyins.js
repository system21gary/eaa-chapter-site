import express from 'express';
import * as Flyins from '../models/flyins.js';
import { transaction } from '../db/index.js';
import * as Events from '../models/events.js';
import { requireAuth, requireEditor } from '../middleware/auth.js';
import { writeLimiter } from '../middleware/rate-limit.js';
import { asyncRoute } from '../middleware/errors.js';
import { validate, f, ValidationError } from '../lib/validate.js';
import { parseLocal, toLocalInput } from '../lib/localtime.js';
import { labelFor } from '../../public/js/time-text.mjs';
import { audit } from '../lib/audit.js';
import { checkFeedUrl, refreshFeed, runFlyinFeeds, lastRun } from '../lib/flyin-feeds.js';
import { airportByCode, radiusMiles } from '../lib/flyin-places.js';
import multer from 'multer';
import { verifyMultipartCsrf } from '../lib/csrf.js';
import { uploadLimiter } from '../middleware/rate-limit.js';
import { weatherFor } from '../lib/aviation-weather.js';
import { flyinIcs, googleCalendarUrl } from '../lib/flyin-ics.js';
import { absoluteUrl } from '../middleware/base-path.js';
import { readList, checkList, assistantPrompt, ListError, MAX_ROWS, COLUMNS } from '../lib/flyin-import.js';

/**
 * Fly-outs: a calendar of fly-ins elsewhere, for members.
 *
 *   /members/flyins              the calendar, with "I'd go" and a chat per event
 *   /members/flyins/new          post a trip to see who wants to come
 *   /members/flyins/:id          one event, the full chat and who is going
 *   /members/flyins/feeds        editors: the calendar feeds read each week
 *   /members/flyins/import       editors: add a list of events (CSV or .ics),
 *                                e.g. one their own AI assistant found
 */

const router = express.Router();
router.use(requireAuth);

const BASE = '/members/flyins';

const AIRPORT_RE = /^[A-Z0-9]{3,4}$/;

const eventSchema = {
  title: f.string({ min: 3, max: 160, label: 'Title' }),
  date: (value) => {
    const raw = String(value ?? '').trim();
    if (!/^\d{4}-\d{2}-\d{2}$/.test(raw) || !parseLocal(raw)) throw 'Choose the date.';
    return raw;
  },
  time: f.time({ label: 'Departure time' }),
  airport: (value) => {
    const raw = String(value ?? '').trim().toUpperCase();
    if (!raw) return null;
    if (!AIRPORT_RE.test(raw)) throw 'Use the airport identifier, like 4B0 or KSCH.';
    return raw;
  },
  location: f.optionalString({ max: 200, label: 'Where' }),
  url: f.url({ label: 'Link' }),
  details: f.optionalString({ max: 2000, label: 'Details' }),
};

/** Form values to stored values. Dates are chapter time (lib/localtime.js). */
function toFields(data) {
  const start = parseLocal(data.time ? `${data.date}T${data.time}` : data.date);
  return {
    title: data.title,
    starts_at: start.toISOString(),
    ends_at: null,
    all_day: !data.time,
    airport: data.airport,
    location: data.location,
    url: data.url,
    details: data.details,
    distance_mi: data.airport ? airportByCode(data.airport)?.miles ?? null : null,
  };
}

const commentBody = f.string({ min: 1, max: 1000, label: 'Message' });

function back(req, res, path, type, message) {
  if (message) req.flash(type, message);
  return req.session.save(() => res.redirect(path));
}

/** Where to send someone after an action from the calendar or the event page. */
function returnPath(req, event) {
  if (req.body.from === 'list') return `${BASE}?chat=${event.id}#flyin-${event.id}`;
  return `${BASE}/${event.id}`;
}

/* --------------------------------------------------------------- calendar */

router.get('/', (req, res) => {
  const show = ['member', 'feed'].includes(req.query.show) ? req.query.show : null;
  // "Found online": feed events and those an editor imported from a list.
  const events = Flyins.upcoming({ viewerId: req.user.id, source: show === 'feed' ? ['feed', 'list'] : show });
  const chats = Flyins.recentComments(events.filter((e) => e.comment_count).map((e) => e.id));
  for (const e of events) {
    e.recent = chats.get(e.id) ?? [];
    e.weather = weatherFor(e.airport);
  }

  // The chapter's own fly-ins sit in the main events calendar; show them here too.
  const chapter = show ? [] : Events.upcomingEvents({ limit: 50 }).filter((e) => e.kind === 'fly-in' && e.status === 'published');
  const all = [
    ...events.map((e) => ({ ...e, type: e.source })),
    ...chapter.map((e) => ({ ...e, type: 'chapter' })),
  ].sort((a, b) => String(a.starts_at).localeCompare(String(b.starts_at)));

  res.render('members/flyins.njk', {
    title: 'Fly-outs',
    robots: 'noindex',
    events: all,
    show,
    openChat: Number(req.query.chat) || null,
    canEditFeeds: ['editor', 'admin'].includes(req.user.role),
    radius: radiusMiles(),
  });
});

/* ------------------------------------------------------------ member trips */

function renderForm(res, { form = {}, errors = {}, event = null, status = 200 } = {}) {
  return res.status(status).render('members/flyin-edit.njk', {
    title: event ? (event.source === 'list' ? 'Edit event' : 'Edit trip') : 'Post a trip',
    robots: 'noindex',
    form,
    errors,
    event,
  });
}

router.get('/new', (req, res) => renderForm(res, { form: {} }));

router.post('/', writeLimiter, (req, res) => {
  let data;
  try {
    data = validate(req.body, eventSchema);
  } catch (err) {
    if (err instanceof ValidationError) return renderForm(res, { form: req.body, errors: err.errors, status: 400 });
    throw err;
  }
  const fields = toFields(data);
  if (new Date(fields.starts_at).getTime() < Date.now() - 24 * 3600 * 1000) {
    return renderForm(res, { form: req.body, errors: { date: 'That date has passed.' }, status: 400 });
  }
  const id = Flyins.createEvent(fields, req.user);
  audit(req, 'flyin.created', { entity: 'flyin', entityId: id, detail: data.title });
  return back(req, res, `${BASE}/${id}`, 'success', 'Posted. You are down as going; members can say they would come and chat about it here.');
});

function loadManaged(req, res, next) {
  const event = Flyins.getEvent(req.params.id);
  if (!event) return next('route');
  if (!Flyins.canManage(req.user, event)) {
    const err = new Error('Only whoever posted this, or an editor, can change it.');
    err.status = 403;
    return next(err);
  }
  req.flyin = event;
  return next();
}

router.get('/:id(\\d+)/edit', loadManaged, (req, res) => {
  const e = req.flyin;
  if (e.source === 'feed') return back(req, res, `${BASE}/${e.id}`, 'error', 'Events from a calendar feed are updated from the feed. You can hide it instead.');
  const [date, time] = toLocalInput(e.starts_at).split('T');
  return renderForm(res, {
    event: e,
    form: {
      title: e.title,
      date,
      time: e.all_day ? '' : labelFor(time),
      airport: e.airport,
      location: e.location,
      url: e.url,
      details: e.details,
    },
  });
});

router.post('/:id(\\d+)/edit', loadManaged, writeLimiter, (req, res) => {
  const e = req.flyin;
  if (e.source === 'feed') return back(req, res, `${BASE}/${e.id}`, 'error', 'Events from a calendar feed are updated from the feed.');
  let data;
  try {
    data = validate(req.body, eventSchema);
  } catch (err) {
    if (err instanceof ValidationError) return renderForm(res, { event: e, form: req.body, errors: err.errors, status: 400 });
    throw err;
  }
  Flyins.updateEvent(e.id, toFields(data));
  audit(req, 'flyin.updated', { entity: 'flyin', entityId: e.id });
  return back(req, res, `${BASE}/${e.id}`, 'success', 'Saved.');
});

router.post('/:id(\\d+)/delete', loadManaged, writeLimiter, (req, res) => {
  const e = req.flyin;
  if (e.source === 'feed') {
    Flyins.setHidden(e.id, true);
    audit(req, 'flyin.hidden', { entity: 'flyin', entityId: e.id, detail: e.title });
    return back(req, res, BASE, 'success', `Hidden "${e.title}". The next feed refresh will not bring it back.`);
  }
  Flyins.deleteEvent(e.id);
  audit(req, 'flyin.deleted', { entity: 'flyin', entityId: e.id, detail: e.title });
  return back(req, res, BASE, 'success', `Deleted "${e.title}" and its chat.`);
});

/* -------------------------------------------------------- one event + chat */

router.get('/:id(\\d+)', (req, res, next) => {
  const event = Flyins.getEvent(req.params.id, { viewerId: req.user.id });
  if (!event || (event.hidden && !Flyins.canManage(req.user, event))) return next();
  const weather = weatherFor(event.airport);
  res.render('members/flyin.njk', {
    title: event.title,
    robots: 'noindex',
    event,
    weather,
    googleCalendar: googleCalendarUrl(event, { pageUrl: absoluteUrl(`${BASE}/${event.id}`), weatherUrl: weather?.url, field: weather?.field }),
    going: Flyins.interested(event.id),
    comments: Flyins.comments(event.id),
    canManage: Flyins.canManage(req.user, event),
    canModerate: ['editor', 'admin'].includes(req.user.role),
  });
});

/** "Add to calendar": this one fly-out as an .ics file. */
router.get('/:id(\\d+)/calendar.ics', (req, res, next) => {
  const event = Flyins.getEvent(req.params.id);
  if (!event || (event.hidden && !Flyins.canManage(req.user, event))) return next();
  const weather = weatherFor(event.airport);
  const body = flyinIcs(event, { pageUrl: absoluteUrl(`${BASE}/${event.id}`), weatherUrl: weather?.url, field: weather?.field });
  res.setHeader('Content-Type', 'text/calendar; charset=utf-8');
  res.setHeader('Content-Disposition', `attachment; filename="fly-out-${event.id}.ics"`);
  return res.send(body);
});

router.post('/:id(\\d+)/interest', writeLimiter, (req, res, next) => {
  const event = Flyins.getEvent(req.params.id);
  if (!event || event.hidden) return next();
  const on = Flyins.toggleInterest(event.id, req.user.id);
  if (req.get('Accept')?.includes('application/json')) {
    return res.json({ ok: true, on, count: Flyins.interested(event.id).length });
  }
  // No #anchor: the form is data-keep-scroll, so the page comes back where you
  // were. An anchor would scroll on top of that and jump to the card (or the
  // bottom of the page, for a card near the end).
  // Back to the same view of the list (Member trips, Found online), or the
  // restored scroll position would land on a different card.
  const show = ['member', 'feed'].includes(req.body.show) ? `?show=${req.body.show}` : '';
  const path = req.body.from === 'list' ? `${BASE}${show}` : `${BASE}/${event.id}`;
  return back(req, res, path, 'success', on ? `You're down for ${event.title}.` : 'Taken off the list.');
});

router.post('/:id(\\d+)/comments', writeLimiter, (req, res, next) => {
  const event = Flyins.getEvent(req.params.id);
  if (!event || event.hidden) return next();
  let body;
  try {
    body = commentBody(req.body.body, 'body');
  } catch (message) {
    if (typeof message !== 'string') throw message;
    return back(req, res, returnPath(req, event), 'error', message);
  }
  Flyins.addComment(event.id, req.user.id, body);
  return back(req, res, returnPath(req, event), null, null);
});

router.post('/:id(\\d+)/comments/:cid(\\d+)/delete', writeLimiter, (req, res, next) => {
  const event = Flyins.getEvent(req.params.id);
  const comment = Flyins.getComment(req.params.cid);
  if (!event || !comment || comment.event_id !== event.id) return next();
  if (comment.user_id !== req.user.id && !['editor', 'admin'].includes(req.user.role)) {
    const err = new Error('You can only delete your own messages.');
    err.status = 403;
    return next(err);
  }
  Flyins.deleteComment(comment.id);
  if (comment.user_id !== req.user.id) audit(req, 'flyin.comment.removed', { entity: 'flyin', entityId: event.id });
  return back(req, res, returnPath(req, event), 'success', 'Message deleted.');
});

/* ------------------------------------------------------------------ feeds */

router.get('/feeds', requireEditor, (req, res) => {
  res.render('members/flyin-feeds.njk', {
    title: 'Fly-in feeds',
    robots: 'noindex',
    feeds: Flyins.listFeeds(),
    lastRun: lastRun(),
    radius: radiusMiles(),
    hidden: Flyins.upcoming({ includeHidden: true }).filter((e) => e.hidden),
    form: {},
    errors: {},
  });
});

router.post(
  '/feeds',
  requireEditor,
  writeLimiter,
  asyncRoute(async (req, res) => {
    let data;
    const renderErr = (errors) =>
      res.status(400).render('members/flyin-feeds.njk', {
        title: 'Fly-in feeds',
        robots: 'noindex',
        feeds: Flyins.listFeeds(),
        lastRun: lastRun(),
        radius: radiusMiles(),
        hidden: Flyins.upcoming({ includeHidden: true }).filter((e) => e.hidden),
        form: req.body,
        errors,
      });
    try {
      data = validate(req.body, {
        name: f.string({ min: 2, max: 80, label: 'Name' }),
        url: f.string({ min: 8, max: 500, label: 'Feed address' }),
        keywords: f.optionalString({ max: 300, label: 'Keywords' }),
      });
    } catch (err) {
      if (err instanceof ValidationError) return renderErr(err.errors);
      throw err;
    }
    let url;
    try {
      url = await checkFeedUrl(data.url);
    } catch (err) {
      return renderErr({ url: err.message });
    }
    let id;
    try {
      id = Flyins.addFeed({ name: data.name, url, keywords: data.keywords }, req.user);
    } catch (err) {
      if (/UNIQUE/.test(err.message)) return renderErr({ url: 'That feed is already listed.' });
      throw err;
    }
    audit(req, 'flyin.feed.added', { entity: 'flyin_feed', entityId: id, detail: url });
    const result = await refreshFeed(Flyins.getFeed(id));
    return back(
      req, res, `${BASE}/feeds`, result.ok ? 'success' : 'error',
      result.ok
        ? `Added. ${result.count} upcoming event${result.count === 1 ? '' : 's'} within ${radiusMiles()} miles found.${result.far ? ` ${result.far} further away left out.` : ''}${result.unplaced ? ` ${result.unplaced} could not be placed; they are hidden below for you to check.` : ''}`
        : `Added, but the first read failed: ${result.error}`
    );
  })
);

router.post('/feeds/refresh', requireEditor, writeLimiter, asyncRoute(async (req, res) => {
  const results = await runFlyinFeeds({ force: true });
  const failed = results.filter((r) => !r.ok).length;
  return back(req, res, `${BASE}/feeds`, failed ? 'error' : 'success',
    results.length ? `Read ${results.length} feed${results.length === 1 ? '' : 's'}${failed ? `; ${failed} failed (see below)` : ''}.` : 'No active feeds to read.');
}));

router.post('/feeds/:id(\\d+)/active', requireEditor, writeLimiter, (req, res, next) => {
  const feed = Flyins.getFeed(req.params.id);
  if (!feed) return next();
  Flyins.setFeedActive(feed.id, !feed.active);
  return back(req, res, `${BASE}/feeds`, 'success', feed.active ? `Paused ${feed.name}.` : `Resumed ${feed.name}.`);
});

router.post('/feeds/:id(\\d+)/delete', requireEditor, writeLimiter, (req, res, next) => {
  const feed = Flyins.getFeed(req.params.id);
  if (!feed) return next();
  Flyins.deleteFeed(feed.id);
  audit(req, 'flyin.feed.deleted', { entity: 'flyin_feed', entityId: feed.id, detail: feed.url });
  return back(req, res, `${BASE}/feeds`, 'success', `Removed ${feed.name} and the events it brought in.`);
});

/* ------------------------------------------------------- import a list */

const IMPORT_MAX_BYTES = 1024 * 1024;
const listUpload = multer({ storage: multer.memoryStorage(), limits: { fileSize: IMPORT_MAX_BYTES, fieldSize: IMPORT_MAX_BYTES, files: 1, fields: 5 } });
function receiveList(req, res, next) {
  listUpload.single('file')(req, res, (err) => {
    if (err) req.uploadProblem = err.code === 'LIMIT_FILE_SIZE' || err.code === 'LIMIT_FIELD_VALUE' ? 'That list is over 1 MB. Split it up.' : 'That upload could not be read.';
    next();
  });
}

/** What the preview shows and what Add re-checks: kept small, the session is not a file store. */
function storeableItems(list) {
  if (list.format !== 'ics') return list.items;
  return list.items.map(({ line, ics }) => ({
    line,
    ics: { ...ics, details: ics.details ? String(ics.details).slice(0, 2000) : null, location: ics.location ? String(ics.location).slice(0, 200) : null },
  }));
}

router.get('/import', requireEditor, (req, res) => {
  const pending = req.session.flyinImport ?? null;
  const results = pending ? checkList(pending) : null;
  const count = (st) => (results ?? []).filter((r) => r.status === st).length;
  res.render('members/flyin-import.njk', {
    title: 'Import fly-ins',
    robots: 'noindex',
    prompt: assistantPrompt(),
    columns: COLUMNS,
    radius: radiusMiles(),
    maxRows: MAX_ROWS,
    pending,
    results,
    counts: results ? { add: count('add'), check: count('check'), skip: count('skip') } : null,
  });
});

router.post('/import/preview', requireEditor, writeLimiter, uploadLimiter, receiveList, verifyMultipartCsrf, (req, res) => {
  const fail = (message) => back(req, res, `${BASE}/import`, 'error', message);
  if (req.uploadProblem) return fail(req.uploadProblem);
  const text = req.file ? req.file.buffer.toString('utf8') : String(req.body.list ?? '');
  let list;
  try {
    list = readList(text);
  } catch (err) {
    if (err instanceof ListError) return fail(err.message);
    throw err;
  }
  req.session.flyinImport = {
    source: req.file ? String(req.file.originalname || 'file').slice(0, 120) : 'pasted list',
    checkedAt: new Date().toISOString(),
    format: list.format,
    items: storeableItems(list),
  };
  audit(req, 'flyin.import.checked', { detail: `${req.session.flyinImport.source}: ${list.items.length} events` });
  return req.session.save(() => res.redirect(`${BASE}/import#preview`));
});

router.post('/import/add', requireEditor, writeLimiter, (req, res) => {
  const pending = req.session.flyinImport;
  if (!pending) return back(req, res, `${BASE}/import`, 'error', 'Nothing to add: check a list first.');
  const withUnplaced = req.body.include_unplaced === '1';
  // Checked again now: the calendar may have changed since the preview.
  const take = checkList(pending).filter((r) => r.status === 'add' || (withUnplaced && r.status === 'check'));
  const ids = [];
  transaction(() => {
    for (const r of take) ids.push(Flyins.createListEvent(r.fields, req.user));
  });
  delete req.session.flyinImport;
  audit(req, 'flyin.import.added', { detail: `${pending.source}: ${ids.length} added` });
  return back(req, res, ids.length ? `${BASE}?show=feed` : `${BASE}/import`, ids.length ? 'success' : 'error',
    ids.length ? `Added ${ids.length} event${ids.length === 1 ? '' : 's'} to the Fly-outs calendar.` : 'Nothing was added: no events in the list passed the checks.');
});

router.post('/import/discard', requireEditor, writeLimiter, (req, res) => {
  delete req.session.flyinImport;
  return back(req, res, `${BASE}/import`, 'success', 'Cleared.');
});

router.post('/:id(\\d+)/unhide', requireEditor, writeLimiter, (req, res, next) => {
  const event = Flyins.getEvent(req.params.id);
  if (!event) return next();
  Flyins.setHidden(event.id, false);
  return back(req, res, `${BASE}/feeds`, 'success', `"${event.title}" is back on the calendar.`);
});

export default router;
