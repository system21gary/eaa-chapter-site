import { toLocalDateInput } from './localtime.js';

/**
 * "Add to calendar" for one fly-out: an .ics file (Apple, Outlook, most
 * phones) and a Google Calendar link. All-day events are written as dates in
 * chapter time, not as midnight UTC (which would show the evening before in
 * New York). A timed event with no end is given TIMED_HOURS.
 */

const TIMED_HOURS = 3;

const esc = (s) =>
  String(s ?? '')
    .replace(/\\/g, '\\\\')
    .replace(/;/g, '\\;')
    .replace(/,/g, '\\,')
    .replace(/\r?\n/g, '\\n');

/** Folds a content line at 73 characters without splitting a character. */
function fold(line) {
  const chars = Array.from(line);
  const out = [];
  for (let i = 0; i < chars.length; i += 73) out.push(chars.slice(i, i + 73).join(''));
  return out.join('\r\n ');
}

const utcStamp = (iso) => new Date(iso).toISOString().replace(/[-:]/g, '').replace(/\.\d{3}/, '');
const ymd = (iso) => toLocalDateInput(iso).replace(/-/g, '');
/** The day after a chapter-time date, as YYYYMMDD (all-day ends are exclusive). */
function nextDay(iso) {
  const [y, m, d] = toLocalDateInput(iso).split('-').map(Number);
  return new Date(Date.UTC(y, m - 1, d + 1)).toISOString().slice(0, 10).replace(/-/g, '');
}

function span(event) {
  if (event.all_day) {
    return { allDay: true, start: ymd(event.starts_at), end: nextDay(event.ends_at || event.starts_at) };
  }
  const end = event.ends_at || new Date(new Date(event.starts_at).getTime() + TIMED_HOURS * 3600_000).toISOString();
  return { allDay: false, start: utcStamp(event.starts_at), end: utcStamp(end) };
}

function where(event) {
  return [event.airport, event.location].filter(Boolean).join(' · ');
}

/** "AWOS-3 132.025, phone 518-884-9289" for the field's own weather station. */
function fieldLine(field) {
  if (!field) return null;
  return `On-field ${[field.type, field.freq].filter(Boolean).join(' ')}${field.phone ? `, phone ${field.phone}` : ''}`;
}

function notes(event, { pageUrl, weatherUrl, field }) {
  return [
    event.details,
    event.url ? `Event details: ${event.url}` : null,
    weatherUrl ? `Weather (METAR/TAF): ${weatherUrl}` : null,
    fieldLine(field),
    `On the EAA 1699 Fly-outs calendar: ${pageUrl}`,
    'Check with the organisers before you fly: dates and NOTAMs change.',
  ].filter(Boolean).join('\n\n');
}

export function flyinIcs(event, { pageUrl, weatherUrl = null, field = null }) {
  const t = span(event);
  const lines = [
    'BEGIN:VCALENDAR',
    'VERSION:2.0',
    'PRODID:-//EAA Chapter 1699//Fly-outs//EN',
    'CALSCALE:GREGORIAN',
    'METHOD:PUBLISH',
    'BEGIN:VEVENT',
    `UID:flyin-${event.id}@eaa1699.org`,
    `DTSTAMP:${utcStamp(event.updated_at || event.created_at || new Date().toISOString())}`,
    t.allDay ? `DTSTART;VALUE=DATE:${t.start}` : `DTSTART:${t.start}`,
    t.allDay ? `DTEND;VALUE=DATE:${t.end}` : `DTEND:${t.end}`,
    fold(`SUMMARY:${esc(event.title)}`),
    where(event) ? fold(`LOCATION:${esc(where(event))}`) : null,
    fold(`DESCRIPTION:${esc(notes(event, { pageUrl, weatherUrl, field }))}`),
    fold(`URL:${pageUrl}`),
    'END:VEVENT',
    'END:VCALENDAR',
  ];
  return `${lines.filter(Boolean).join('\r\n')}\r\n`;
}

export function googleCalendarUrl(event, { pageUrl, weatherUrl = null, field = null }) {
  const t = span(event);
  const params = new URLSearchParams({
    action: 'TEMPLATE',
    text: event.title,
    dates: `${t.start}/${t.end}`,
    details: notes(event, { pageUrl, weatherUrl, field }),
  });
  if (where(event)) params.set('location', where(event));
  if (!t.allDay) params.set('ctz', 'America/New_York');
  return `https://calendar.google.com/calendar/render?${params.toString()}`;
}
