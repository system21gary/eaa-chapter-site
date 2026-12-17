import dns from 'node:dns/promises';
import net from 'node:net';
import { get, run, nowIso } from '../db/index.js';
import * as Flyins from '../models/flyins.js';
import { TZ, zonedToUtc } from './localtime.js';
import { locate, radiusMiles } from './flyin-places.js';

/**
 * The weekly fly-in collector.
 *
 * Reads public iCalendar (.ics) feeds that an editor has listed (a chapter's
 * calendar, a Google Calendar's public address, an airport's events page that
 * offers "subscribe") and copies the next year's events into the fly-out
 * calendar. It does not scrape web pages or social media: those change shape
 * without warning, usually need a login, and most forbid it in their terms. A
 * feed is a published, stable, permitted way to share a calendar.
 *
 * Runs from the scheduler tick, at most once every 7 days (and on demand from
 * the Feeds page). A feed that fails is recorded and tried again next week;
 * the others carry on.
 *
 * Only fly-ins within config.flyins.radiusMiles (200 by default) of 4B0 are
 * kept. Each event is placed from its airport identifier, airport name or town
 * (lib/flyin-places.js). One that cannot be placed is kept but hidden, listed
 * on the Feeds page for an editor to show or leave.
 */

const WEEK_MS = 7 * 24 * 3600 * 1000;
const HORIZON_DAYS = 365;
const MAX_BYTES = 5 * 1024 * 1024;
const TIMEOUT_MS = 20000;
const STATE_KEY = 'flyin_feeds_last_run';

/* --------------------------------------------------------------- fetching */

/** Refuses addresses inside the server's own network, so a feed URL cannot be used to probe it. */
function isPrivateAddress(ip) {
  if (net.isIPv4(ip)) {
    const [a, b] = ip.split('.').map(Number);
    return a === 10 || a === 127 || a === 0 || (a === 169 && b === 254) || (a === 172 && b >= 16 && b <= 31) || (a === 192 && b === 168) || (a === 100 && b >= 64 && b <= 127);
  }
  const v = ip.toLowerCase();
  return v === '::1' || v === '::' || v.startsWith('fc') || v.startsWith('fd') || v.startsWith('fe80') || v.startsWith('::ffff:127.') || v.startsWith('::ffff:10.') || v.startsWith('::ffff:192.168.');
}

export async function checkFeedUrl(raw) {
  let url;
  try {
    url = new URL(String(raw).trim().replace(/^webcal:\/\//i, 'https://'));
  } catch {
    throw new Error('That is not a web address.');
  }
  if (!['http:', 'https:'].includes(url.protocol)) throw new Error('Use an http:// or https:// (or webcal://) address.');
  if (url.username || url.password) throw new Error('Feed addresses with a user name or password are not accepted.');
  const addrs = await dns.lookup(url.hostname, { all: true }).catch(() => []);
  if (!addrs.length) throw new Error(`Could not find ${url.hostname}.`);
  if (addrs.some((a) => isPrivateAddress(a.address))) throw new Error('That address points inside a private network.');
  return url.toString();
}

async function fetchText(rawUrl) {
  const url = await checkFeedUrl(rawUrl);
  const res = await fetch(url, {
    redirect: 'follow',
    signal: AbortSignal.timeout(TIMEOUT_MS),
    headers: { 'User-Agent': 'EAA-chapter-calendar/1.0 (weekly fly-in calendar)', Accept: 'text/calendar, text/plain;q=0.8, */*;q=0.1' },
  });
  if (!res.ok) throw new Error(`The feed answered ${res.status} ${res.statusText}.`);
  if (res.url && res.url !== url) await checkFeedUrl(res.url); // a redirect must not lead inside either
  const reader = res.body.getReader();
  const chunks = [];
  let size = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    size += value.length;
    if (size > MAX_BYTES) {
      await reader.cancel();
      throw new Error('The feed is larger than 5 MB.');
    }
    chunks.push(value);
  }
  const text = Buffer.concat(chunks).toString('utf8');
  if (!/BEGIN:VCALENDAR/i.test(text)) throw new Error('That address did not return a calendar (.ics) feed.');
  return text;
}

/* ---------------------------------------------------------------- parsing */

const WINDOWS_ZONES = {
  'eastern standard time': 'America/New_York',
  'central standard time': 'America/Chicago',
  'mountain standard time': 'America/Denver',
  'pacific standard time': 'America/Los_Angeles',
  'us eastern standard time': 'America/Indiana/Indianapolis',
};

function zoneOk(tz) {
  try {
    new Intl.DateTimeFormat('en-US', { timeZone: tz });
    return true;
  } catch {
    return false;
  }
}

/** Wall-clock time in any zone to a UTC Date. Same two-candidate approach as localtime.js. */
function wallToUtc(tz, y, mo, d, h, mi, s = 0) {
  if (tz === TZ) return zonedToUtc(y, mo, d, h, mi);
  const fmt = new Intl.DateTimeFormat('en-US', { timeZone: tz, hourCycle: 'h23', year: 'numeric', month: 'numeric', day: 'numeric', hour: 'numeric', minute: 'numeric', second: 'numeric' });
  const offsetAt = (ts) => {
    const p = Object.fromEntries(fmt.formatToParts(new Date(ts)).map((x) => [x.type, x.value]));
    return Date.UTC(+p.year, +p.month - 1, +p.day, +p.hour, +p.minute, +p.second) - ts;
  };
  const guess = Date.UTC(y, mo - 1, d, h, mi, s);
  const first = guess - offsetAt(guess);
  return new Date(guess - offsetAt(first));
}

/** An iCalendar date or date-time value, with its parameters, to { iso, allDay }. */
export function parseIcsDate(value, params = {}) {
  const m = /^(\d{4})(\d{2})(\d{2})(?:T(\d{2})(\d{2})(\d{2})?(Z)?)?$/.exec(String(value).trim());
  if (!m) return null;
  const [y, mo, d] = [+m[1], +m[2], +m[3]];
  if (!m[4] || params.VALUE === 'DATE') return { iso: zonedToUtc(y, mo, d, 0, 0).toISOString(), allDay: true, ymd: [y, mo, d] };
  const [h, mi, s] = [+m[4], +m[5], +(m[6] ?? 0)];
  if (m[7]) return { iso: new Date(Date.UTC(y, mo - 1, d, h, mi, s)).toISOString(), allDay: false };
  let tz = String(params.TZID ?? '').replace(/^"|"$/g, '');
  tz = WINDOWS_ZONES[tz.toLowerCase()] ?? tz;
  if (!tz || !zoneOk(tz)) tz = TZ; // a floating time, or a zone we cannot place: read it as chapter time
  return { iso: wallToUtc(tz, y, mo, d, h, mi, s).toISOString(), allDay: false };
}

const unescapeText = (v) => String(v).replace(/\\n/gi, '\n').replace(/\\([,;\\])/g, '$1').trim();

/** The VEVENTs in a feed, as plain objects of their properties. */
export function parseIcs(text) {
  const lines = String(text).replace(/\r\n[ \t]/g, '').replace(/\n[ \t]/g, '').split(/\r?\n/);
  const events = [];
  let cur = null;
  for (const line of lines) {
    if (/^BEGIN:VEVENT$/i.test(line)) cur = {};
    else if (/^END:VEVENT$/i.test(line)) {
      if (cur) events.push(cur);
      cur = null;
    } else if (cur) {
      const colon = line.search(/:(?=(?:[^"]*"[^"]*")*[^"]*$)/);
      if (colon < 0) continue;
      const [name, ...paramParts] = line.slice(0, colon).split(';');
      const params = Object.fromEntries(paramParts.map((p) => {
        const i = p.indexOf('=');
        return [p.slice(0, i).toUpperCase(), p.slice(i + 1)];
      }));
      const key = name.toUpperCase();
      if (!(key in cur)) cur[key] = { value: line.slice(colon + 1), params };
    }
  }
  return events;
}

/** "Pancake breakfast (KSCH)" -> "KSCH". Only a clear identifier: in brackets, or a K-prefixed four-letter code. */
function airportFrom(...texts) {
  for (const t of texts) {
    const s = String(t ?? '');
    const m = /\(([A-Z0-9]{3,4})\)/.exec(s) || /\b(K[A-Z]{3})\b/.exec(s);
    if (m) return m[1];
  }
  return null;
}

const clip = (v, n) => (v == null ? null : String(v).slice(0, n));

/** Turns parsed VEVENTs into calendar rows for the next year, applying the feed's keywords. */
export function eventsFromIcs(text, { keywords = null, now = new Date() } = {}) {
  const words = String(keywords ?? '').split(',').map((w) => w.trim().toLowerCase()).filter(Boolean);
  const from = now.getTime() - 24 * 3600 * 1000;
  const until = now.getTime() + HORIZON_DAYS * 24 * 3600 * 1000;
  const out = [];
  for (const ev of parseIcs(text)) {
    if (!ev.DTSTART || !ev.SUMMARY) continue;
    if (String(ev.STATUS?.value ?? '').toUpperCase() === 'CANCELLED') continue;
    if (ev['RECURRENCE-ID']) continue; // a changed instance of a repeating event; the series is not expanded
    const start = parseIcsDate(ev.DTSTART.value, ev.DTSTART.params);
    if (!start) continue;
    const t = new Date(start.iso).getTime();
    if (t < from || t > until) continue;
    let end = ev.DTEND ? parseIcsDate(ev.DTEND.value, ev.DTEND.params) : null;
    // An all-day DTEND is exclusive: a one-day event ends "the next day". Store no end for that.
    if (end && start.allDay && end.allDay && new Date(end.iso).getTime() - t <= 24 * 3600 * 1000 + 3600 * 1000) end = null;
    const title = unescapeText(ev.SUMMARY.value);
    const details = ev.DESCRIPTION ? unescapeText(ev.DESCRIPTION.value) : null;
    const location = ev.LOCATION ? unescapeText(ev.LOCATION.value) : null;
    if (words.length) {
      const hay = `${title} ${details ?? ''} ${location ?? ''}`.toLowerCase();
      if (!words.some((w) => hay.includes(w))) continue;
    }
    const url = ev.URL && /^https?:\/\//i.test(ev.URL.value) ? ev.URL.value.trim() : null;
    out.push({
      uid: clip(ev.UID?.value || `${ev.DTSTART.value}-${title}`, 300),
      title: clip(title, 160),
      starts_at: start.iso,
      ends_at: end ? end.iso : null,
      all_day: start.allDay,
      airport: airportFrom(title, location),
      location: clip(location, 200),
      url: clip(url, 500),
      details: clip(details, 2000),
    });
  }
  return out;
}

/**
 * Places each event and applies the distance limit. Returns the events to keep
 * (with airport, distance and `unplaced` filled in) and counts of what was
 * left out or could not be placed.
 */
export function placeEvents(events) {
  const limit = radiusMiles();
  const kept = [];
  let far = 0;
  let unplaced = 0;
  for (const ev of events) {
    const place = locate(ev);
    if (place?.far || (place && place.miles > limit)) {
      far++;
      continue;
    }
    if (!place) unplaced++;
    kept.push({ ...ev, airport: ev.airport ?? place?.code ?? null, distance_mi: place?.miles ?? null, unplaced: !place });
  }
  return { kept, far, unplaced };
}

/* ----------------------------------------------------------------- running */

export async function refreshFeed(feed, { now = new Date() } = {}) {
  try {
    const text = await fetchText(feed.url);
    const { kept, far, unplaced } = placeEvents(eventsFromIcs(text, { keywords: feed.keywords, now }));
    for (const ev of kept) Flyins.upsertFromFeed(feed.id, ev);
    const removed = Flyins.pruneFeed(feed.id, new Set(kept.map((e) => e.uid)));
    const notes = [
      far ? `${far} over ${radiusMiles()} miles away left out` : '',
      unplaced ? `${unplaced} could not be placed (hidden, see below)` : '',
      removed ? `${removed} no longer listed removed` : '',
    ].filter(Boolean);
    Flyins.recordFeedRun(feed.id, { status: `ok${notes.length ? `: ${notes.join('; ')}` : ''}`, count: kept.length - unplaced });
    return { ok: true, count: kept.length - unplaced, far, unplaced };
  } catch (err) {
    const message = err.name === 'TimeoutError' ? 'The feed did not answer in time.' : err.message;
    Flyins.recordFeedRun(feed.id, { status: `failed: ${String(message).slice(0, 200)}`, count: null });
    return { ok: false, error: message };
  }
}

export function lastRun() {
  return get('SELECT value FROM app_state WHERE key = ?', [STATE_KEY])?.value ?? null;
}

/** Called from the scheduler tick. Does nothing unless a week has passed, or `force`. */
export async function runFlyinFeeds({ now = new Date(), force = false } = {}) {
  const last = lastRun();
  if (!force && last && now.getTime() - new Date(last).getTime() < WEEK_MS) return null;
  // Claim the run first, so a slow fetch cannot be started twice.
  run(
    `INSERT INTO app_state (key, value, updated_at) VALUES (?, ?, ?)
     ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at`,
    [STATE_KEY, now.toISOString(), nowIso()]
  );
  const results = [];
  for (const feed of Flyins.listFeeds().filter((f) => f.active)) {
    results.push({ feed: feed.name, ...(await refreshFeed(feed, { now })) });
  }
  if (results.length) console.log(`[flyins] refreshed ${results.length} feed(s): ${results.map((r) => `${r.feed} ${r.ok ? r.count : 'failed'}`).join(', ')}`);
  return results;
}
