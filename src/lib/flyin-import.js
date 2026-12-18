import { parseDelimited } from './csv.js';
import { parseLocal, toLocalDateInput } from './localtime.js';
import { eventsFromIcs } from './flyin-feeds.js';
import { locate, radiusMiles } from './flyin-places.js';
import { parseTime } from '../../public/js/time-text.mjs';
import * as Flyins from '../models/flyins.js';

/**
 * Importing a list of fly-ins an editor has found elsewhere, typically by
 * asking their own AI assistant (the site has no AI of its own). The list is
 * CSV in the shape the import page's prompt asks for, or an .ics calendar.
 * Every row is checked and shown before anything is added; only rows that
 * pass are added, as source 'list'.
 *
 * The site does not trust the list: dates must be real and in the future,
 * links must be http(s), places are worked out from the site's own airport
 * table (the list's distance, if any, is ignored), and anything further than
 * the fly-out radius is left out, the same rule as the weekly feeds.
 */

export const MAX_ROWS = 300;
export const COLUMNS = ['date', 'time', 'end_date', 'title', 'airport', 'town', 'state', 'link', 'details'];

/** Other headings an assistant might use, to the canonical column. */
const ALIASES = {
  date: 'date', start: 'date', start_date: 'date', starts: 'date', event_date: 'date', day: 'date',
  time: 'time', start_time: 'time',
  end_date: 'end_date', end: 'end_date', ends: 'end_date', finish: 'end_date', last_day: 'end_date',
  title: 'title', name: 'title', event: 'title', event_name: 'title',
  airport: 'airport', airport_id: 'airport', airport_code: 'airport', identifier: 'airport', icao: 'airport', faa: 'airport', faa_id: 'airport',
  town: 'town', city: 'town', location: 'town',
  state: 'state', province: 'state',
  link: 'link', url: 'link', website: 'link', source: 'link', source_url: 'link',
  details: 'details', description: 'details', notes: 'details', summary: 'details',
};

export class ListError extends Error {}

const key = (h) => String(h ?? '').trim().toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^_|_$/g, '');
const clean = (v, max) => {
  const t = String(v ?? '').replace(/\s+/g, ' ').trim();
  return t ? t.slice(0, max) : null;
};

/** "2027-05-16" or "5/16/2027" -> "2027-05-16"; anything else -> null. */
export function isoDate(raw) {
  const t = String(raw ?? '').trim();
  let y, m, d;
  let r = /^(\d{4})-(\d{1,2})-(\d{1,2})$/.exec(t);
  if (r) [, y, m, d] = r;
  else if ((r = /^(\d{1,2})\/(\d{1,2})\/(\d{4})$/.exec(t))) [, m, d, y] = r;
  else return null;
  const iso = `${y}-${String(m).padStart(2, '0')}-${String(d).padStart(2, '0')}`;
  // Rejects 2027-02-30 and the like: the date must survive a round trip.
  const back = new Date(`${iso}T12:00:00Z`);
  return Number.isNaN(back.getTime()) || back.toISOString().slice(0, 10) !== iso ? null : iso;
}

function safeLink(raw) {
  const t = String(raw ?? '').trim();
  if (!t) return { url: null };
  try {
    const u = new URL(t);
    if (!['http:', 'https:'].includes(u.protocol)) return { url: null, warning: 'Link ignored: only web (http/https) links are kept.' };
    return { url: u.toString().slice(0, 500) };
  } catch {
    return { url: null, warning: 'Link ignored: it is not a web address.' };
  }
}

/* ----------------------------------------------------------------- reading */

/**
 * Text (pasted, or a file's contents) to candidate events:
 * [{ line, title, date, time, endDate, airport, town, state, link, details }]
 * for CSV, or the feed reader's events for .ics.
 */
export function readList(text) {
  const raw = String(text ?? '').replace(/^﻿/, '');
  if (!raw.trim()) throw new ListError('Paste the list or choose a file first.');
  if (/BEGIN:VCALENDAR/i.test(raw)) {
    // As the weekly feeds do: the next twelve months only. A calendar file often
    // holds years of history, which would only clutter the preview.
    const events = eventsFromIcs(raw);
    if (!events.length) throw new ListError('That calendar has no events in the next twelve months.');
    return { format: 'ics', items: events.slice(0, MAX_ROWS).map((e, i) => ({ line: i + 1, ics: e })) };
  }
  // Assistants often wrap CSV in a ``` code block, with a sentence before or after it.
  const fenced = /```[a-z]*\s*\n([\s\S]*?)```/i.exec(raw);
  const body = fenced ? fenced[1] : raw;
  const rows = parseDelimited(body.trim());
  const headerAt = rows.findIndex((r) => r.map(key).filter((h) => ALIASES[h]).length >= 2);
  if (headerAt < 0) {
    throw new ListError(`No heading line found. The first line of the list should name the columns: ${COLUMNS.join(',')}`);
  }
  const map = rows[headerAt].map((h) => ALIASES[key(h)] ?? null);
  for (const need of ['date', 'title']) {
    if (!map.includes(need)) throw new ListError(`The list has no "${need}" column. Expected: ${COLUMNS.join(',')}`);
  }
  const items = [];
  rows.slice(headerAt + 1).forEach((r, i) => {
    if (!r.some((c) => String(c ?? '').trim())) return;
    const item = { line: headerAt + i + 2 };
    map.forEach((col, j) => {
      if (col && item[col] == null) item[col] = r[j];
    });
    items.push(item);
  });
  if (!items.length) throw new ListError('The list has a heading line but no events under it.');
  if (items.length > MAX_ROWS) throw new ListError(`That list has ${items.length} events; the limit is ${MAX_ROWS} at a time.`);
  return { format: 'csv', items };
}

/* ---------------------------------------------------------------- checking */

/** A CSV item to the fields stored, with errors and warnings. */
function fromCsv(item) {
  const errors = [];
  const warnings = [];
  const title = clean(item.title, 160);
  if (!title || title.length < 3) errors.push('No title.');
  const date = isoDate(item.date);
  if (!date) errors.push(item.date ? `"${clean(item.date, 30)}" is not a date. Use YYYY-MM-DD.` : 'No date.');
  let time = null;
  const t = parseTime(item.time);
  if (!t.empty) {
    if (t.ok) time = t.value;
    else warnings.push(`Time "${clean(item.time, 20)}" not understood (${t.message}); added as all day.`);
  }
  let endDate = null;
  if (String(item.end_date ?? '').trim()) {
    endDate = isoDate(item.end_date);
    if (!endDate) warnings.push(`End date "${clean(item.end_date, 30)}" not understood; ignored.`);
    else if (date && endDate < date) {
      warnings.push('End date is before the start; ignored.');
      endDate = null;
    } else if (endDate === date) endDate = null;
  }
  const link = safeLink(item.link);
  if (link.warning) warnings.push(link.warning);
  const airport = clean(item.airport, 8)?.toUpperCase().replace(/[^A-Z0-9]/g, '') || null;
  const town = clean(item.town, 80);
  const state = clean(item.state, 40);
  // An airport name (the API takes one) helps place the event: "Saratoga County Airport, Saratoga Springs, NY".
  const location = [clean(item.airport_name, 100), town, state].filter(Boolean).join(', ') || null;
  const eventType = clean(item.event_type, 60);
  const notes = clean(item.details, 2000);

  let starts = null;
  let ends = null;
  if (date) {
    starts = parseLocal(time ? `${date}T${time}` : date);
    // A multi-day event ends at the end of its last day (stored as the start of that day, like all-day events).
    if (endDate) ends = parseLocal(endDate);
  }
  return {
    errors,
    warnings,
    fields: {
      title,
      starts_at: starts?.toISOString() ?? null,
      ends_at: ends?.toISOString() ?? null,
      all_day: !time,
      airport: airport && /^[A-Z0-9]{3,4}$/.test(airport) ? airport : null,
      location,
      url: link.url,
      details: eventType && !(title ?? '').toLowerCase().includes(eventType.toLowerCase()) ? clean(`${eventType}. ${notes ?? ''}`, 2000) : notes,
    },
    airportGiven: airport,
  };
}

function fromIcs(ev) {
  return {
    errors: [],
    warnings: [],
    fields: {
      title: clean(ev.title, 160),
      starts_at: ev.starts_at,
      ends_at: ev.ends_at,
      all_day: ev.all_day,
      airport: ev.airport,
      location: clean(ev.location, 200),
      url: safeLink(ev.url).url,
      details: clean(ev.details, 2000),
    },
    airportGiven: ev.airport,
  };
}

const norm = (s) => String(s ?? '').toLowerCase().replace(/[^a-z0-9]+/g, '');
const sameTitle = (a, b) => {
  const x = norm(a);
  const y = norm(b);
  if (!x || !y) return false;
  if (x === y) return true;
  const [short, long] = x.length < y.length ? [x, y] : [y, x];
  return short.length >= 8 && long.includes(short);
};
const sameEvent = (a, b) =>
  toLocalDateInput(a.starts_at) === toLocalDateInput(b.starts_at) &&
  ((a.airport && b.airport && a.airport === b.airport) || sameTitle(a.title, b.title));

/**
 * Checks every item. Each result: { line, status, code, reason, warnings,
 * fields, place }. status is 'add', 'skip' (with the reason), or 'check' (it
 * could not be placed, so the distance is unknown; added only when the editor
 * asks). `code` says why a row was skipped: 'invalid' (missing or bad fields),
 * 'past', 'far', 'repeat' (an earlier line) or 'duplicate' (already on the
 * calendar, with `existingId`). `place` describes how it was placed.
 *
 * For the API's PATCH: `excludeId` leaves the event being edited out of the
 * duplicate check, and `fixedPlace` ({ airport, miles }) keeps the stored
 * place and distance instead of working them out again (an edit that does not
 * touch the location is not re-checked against today's distance limit).
 */
export function checkList({ format, items }, { now = new Date(), excludeId = null, fixedPlace = null } = {}) {
  const limit = radiusMiles();
  const today = toLocalDateInput(now.toISOString());
  const results = [];
  const accepted = [];
  for (const item of items) {
    const { errors, warnings, fields, airportGiven } = format === 'ics' ? fromIcs(item.ics) : fromCsv(item);
    const out = { line: item.line, status: 'skip', reason: null, warnings, fields, place: null };
    results.push(out);
    if (errors.length) {
      out.code = 'invalid';
      out.reason = errors.join(' ');
      continue;
    }
    const lastDay = toLocalDateInput(fields.ends_at ?? fields.starts_at);
    if (lastDay < today) {
      out.code = 'past';
      out.reason = 'Already happened.';
      continue;
    }
    if (fixedPlace) {
      fields.airport = fixedPlace.airport ?? fields.airport;
      fields.distance_mi = fixedPlace.miles ?? null;
      out.place = fields.airport ? `${fields.airport}${fields.distance_mi != null ? `, ${fields.distance_mi} mi` : ''}` : null;
      if (accepted.some((a) => sameEvent(a, fields))) {
        out.code = 'repeat';
        out.reason = 'Same event as an earlier line in this list.';
        continue;
      }
      out.status = 'add';
      accepted.push(fields);
      continue;
    }
    const place = locate({ airport: fields.airport, title: fields.title, location: fields.location, details: fields.details });
    if (place?.far || (place && place.miles > limit)) {
      out.code = 'far';
      out.reason = place.miles ? `${place.miles} miles from 4B0, over the ${limit}-mile limit.` : `In ${place.state}, over ${limit} miles away.`;
      continue;
    }
    if (place) {
      // Keep the identifier the list gave; otherwise use the one the site found.
      fields.airport = fields.airport ?? place.code ?? null;
      fields.distance_mi = place.miles;
      out.place = `${fields.airport ?? place.code}${place.name ? ` ${place.name}` : ''}, ${place.miles} mi`;
    } else {
      fields.distance_mi = null;
      out.reason = airportGiven
        ? `Airport ${airportGiven} is not one the site knows within ${limit} miles, and no town it recognises was given. It may be far away, or the identifier may be wrong.`
        : `No airport or town the site recognises, so its distance is unknown.`;
    }
    if (accepted.some((a) => sameEvent(a, fields))) {
      out.code = 'repeat';
      out.reason = 'Same event as an earlier line in this list.';
      continue;
    }
    // 'check': could not be placed; added only if the editor asks for it.
    out.status = place ? 'add' : 'check';
    accepted.push(fields);
  }
  // Against what is already on the calendar (any kind, hidden ones too).
  const adding = results.filter((r) => r.status !== 'skip');
  if (adding.length) {
    const times = adding.map((r) => new Date(r.fields.starts_at).getTime());
    const existing = Flyins.startingBetween(
      new Date(Math.min(...times) - 2 * 86_400_000).toISOString(),
      new Date(Math.max(...times) + 2 * 86_400_000).toISOString()
    ).filter((e) => e.id !== excludeId);
    for (const r of adding) {
      const hit = existing.find((e) => sameEvent(e, r.fields));
      if (hit) {
        r.status = 'skip';
        r.code = 'duplicate';
        r.reason = `Already on the calendar${hit.hidden ? ' (hidden)' : ''}: "${hit.title}".`;
        r.existingId = hit.id;
      }
    }
  }
  return results;
}

/** The prompt shown on the import page, with today's dates and the radius filled in. */
export function assistantPrompt({ now = new Date() } = {}) {
  const from = toLocalDateInput(now.toISOString());
  const to = toLocalDateInput(new Date(now.getTime() + 365 * 86_400_000).toISOString());
  const limit = radiusMiles();
  return `Find public fly-ins, fly-in breakfasts, pancake breakfasts, airport open houses and similar general aviation events that pilots can fly to, at airports within ${limit} statute miles of South Albany Airport (4B0), Albany, New York.

Only include events with a published date between ${from} and ${to}. Look at EAA chapter websites and calendars, airport and FBO websites, flying club and aviation museum websites, state aviation calendars and aviation event listings.

Reply with a CSV only, in a code block, with exactly this heading line and one event per line:
${COLUMNS.join(',')}

- date and end_date: YYYY-MM-DD. Leave end_date blank unless it runs over several days.
- time: the start time, like 8:00 am. Blank if not published.
- airport: the FAA or ICAO identifier, like KSCH or 5B2. Blank if unsure.
- town and state: the airport's town, and the two-letter state or province code.
- link: the page where you found the event. Required.
- details: one short sentence (what it is, who runs it). No line breaks.
- Put double quotes around any field that contains a comma.

Do not invent events, dates or identifiers. If you are not sure of a field, leave it blank. Skip events you cannot link to.`;
}
