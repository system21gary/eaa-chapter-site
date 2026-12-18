import { all, get, run, nowIso, transaction } from '../db/index.js';

/**
 * The fly-out calendar: fly-ins elsewhere that members might go to.
 *
 *   source 'feed'    found in a public calendar feed by the weekly collector
 *   source 'member'  a trip a member posted to see who wants to come along
 *   source 'list'    imported by an editor from a list (lib/flyin-import.js),
 *                    for example one their own AI assistant put together
 *
 * Every event has an "I'd go" list (flyin_interest) and a plain-text chat
 * (flyin_comments). The chapter's own fly-ins stay in the events table; the
 * calendar page shows them alongside, read-only.
 */

const LIST_SQL = `
  SELECT e.*, f.name AS feed_name, k.name AS api_key_name,
         u.first_name AS creator_first, u.last_name AS creator_last, u.display_name AS creator_display,
         (SELECT COUNT(*) FROM flyin_interest i WHERE i.event_id = e.id) AS interest_count,
         (SELECT COUNT(*) FROM flyin_comments c WHERE c.event_id = e.id) AS comment_count,
         (SELECT MAX(c.created_at) FROM flyin_comments c WHERE c.event_id = e.id) AS last_comment_at
    FROM flyin_events e
    LEFT JOIN flyin_feeds f ON f.id = e.feed_id
    LEFT JOIN users u ON u.id = e.created_by
    LEFT JOIN api_keys k ON k.id = e.api_key_id
`;

/**
 * Events that have not finished yet, soonest first. An all-day event is stored
 * at the start of its day, so it stays listed for the whole of that day; a
 * timed one with no end stays for 24 hours after it starts. `viewerId` adds
 * `interested`. Nothing deletes finished events (Gary, Dec 2026: leave them).
 */
export function upcoming({ viewerId = null, source = null, includeHidden = false, now = new Date() } = {}) {
  const where = ['COALESCE(e.ends_at, e.starts_at) >= CASE WHEN e.all_day = 1 OR e.ends_at IS NULL THEN ? ELSE ? END'];
  const params = [
    new Date(now.getTime() - (24 * 3600 * 1000)).toISOString(),
    now.toISOString(),
  ];
  if (!includeHidden) where.push('e.hidden = 0');
  if (source) {
    const sources = [].concat(source);
    where.push(`e.source IN (${sources.map(() => '?').join(', ')})`);
    params.push(...sources);
  }
  const rows = all(`${LIST_SQL} WHERE ${where.join(' AND ')} ORDER BY e.starts_at, e.id LIMIT 300`, params);
  if (viewerId) {
    const mine = new Set(all('SELECT event_id FROM flyin_interest WHERE user_id = ?', [viewerId]).map((r) => r.event_id));
    for (const r of rows) r.interested = mine.has(r.id);
  }
  return rows;
}

export function getEvent(id, { viewerId = null } = {}) {
  if (!Number.isInteger(Number(id))) return null;
  const e = get(`${LIST_SQL} WHERE e.id = ?`, [Number(id)]);
  if (!e) return null;
  if (viewerId) e.interested = Boolean(get('SELECT 1 AS x FROM flyin_interest WHERE event_id = ? AND user_id = ?', [e.id, viewerId]));
  return e;
}

export function createEvent(fields, user) {
  const ts = nowIso();
  const info = run(
    `INSERT INTO flyin_events (source, title, starts_at, ends_at, all_day, airport, location, url, details, distance_mi, created_by, created_at, updated_at)
     VALUES ('member', ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
    [fields.title, fields.starts_at, fields.ends_at, fields.all_day ? 1 : 0, fields.airport, fields.location, fields.url, fields.details, fields.distance_mi ?? null, user.id, ts, ts]
  );
  const id = Number(info.lastInsertRowid);
  // Whoever posts a trip is going.
  run('INSERT OR IGNORE INTO flyin_interest (event_id, user_id, created_at) VALUES (?, ?, ?)', [id, user.id, ts]);
  return id;
}

export function updateEvent(id, fields) {
  run(
    `UPDATE flyin_events SET title = ?, starts_at = ?, ends_at = ?, all_day = ?, airport = ?, location = ?, url = ?, details = ?, distance_mi = ?, updated_at = ?
      WHERE id = ? AND source IN ('member', 'list')`,
    [fields.title, fields.starts_at, fields.ends_at, fields.all_day ? 1 : 0, fields.airport, fields.location, fields.url, fields.details, fields.distance_mi ?? null, nowIso(), Number(id)]
  );
}

/**
 * Adds one event found online: from an editor's imported list (`user`), or
 * posted through the API (`apiKeyId`, no member as its creator). Nobody is
 * marked as going. `held` adds it hidden as 'unplaced', for an editor to check
 * on the Feeds page.
 */
export function createListEvent(fields, user, { apiKeyId = null, held = false } = {}) {
  const ts = nowIso();
  const info = run(
    `INSERT INTO flyin_events (source, title, starts_at, ends_at, all_day, airport, location, url, details, distance_mi, created_by, api_key_id, hidden, hide_reason, created_at, updated_at)
     VALUES ('list', ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
    [fields.title, fields.starts_at, fields.ends_at, fields.all_day ? 1 : 0, fields.airport, fields.location, fields.url, fields.details, fields.distance_mi ?? null,
      user?.id ?? null, apiKeyId, held ? 1 : 0, held ? 'unplaced' : null, ts, ts]
  );
  return Number(info.lastInsertRowid);
}

/**
 * Holds an event as 'unplaced' (hidden for an editor to check), or releases it
 * from that hold. Releasing leaves an event hidden by hand ('manual') alone.
 */
export function setUnplaced(id, held) {
  if (held) run("UPDATE flyin_events SET hidden = 1, hide_reason = 'unplaced', updated_at = ? WHERE id = ?", [nowIso(), Number(id)]);
  else run("UPDATE flyin_events SET hidden = 0, hide_reason = NULL, updated_at = ? WHERE id = ? AND hide_reason = 'unplaced'", [nowIso(), Number(id)]);
}

/** Every fly-out (hidden ones too) starting in a window, for the API's GET. */
export function listForApi(from, to) {
  return all(`${LIST_SQL} WHERE e.starts_at >= ? AND e.starts_at < ? ORDER BY e.starts_at, e.id LIMIT 1000`, [from, to]);
}

/** Events of any kind (hidden ones too) starting between two instants, for duplicate checks. */
export function startingBetween(from, to) {
  return all('SELECT id, source, title, starts_at, airport, hidden FROM flyin_events WHERE starts_at >= ? AND starts_at < ? ORDER BY starts_at', [from, to]);
}

export function deleteEvent(id) {
  run('DELETE FROM flyin_events WHERE id = ?', [Number(id)]);
}

export function setHidden(id, hidden) {
  run('UPDATE flyin_events SET hidden = ?, hide_reason = ?, updated_at = ? WHERE id = ?', [hidden ? 1 : 0, hidden ? 'manual' : null, nowIso(), Number(id)]);
}

/** Who posted it, or which feed it came from, can change it; so can editors and admins. */
export const canManage = (user, event) =>
  Boolean(user) && (['editor', 'admin'].includes(user.role) || (event.source === 'member' && event.created_by === user.id));

/* --------------------------------------------------------------- interest */

/** Turns "I'd go" on or off. Returns the new state. */
export function toggleInterest(eventId, userId) {
  return transaction(() => {
    const had = get('SELECT 1 AS x FROM flyin_interest WHERE event_id = ? AND user_id = ?', [eventId, userId]);
    if (had) run('DELETE FROM flyin_interest WHERE event_id = ? AND user_id = ?', [eventId, userId]);
    else run('INSERT INTO flyin_interest (event_id, user_id, created_at) VALUES (?, ?, ?)', [eventId, userId, nowIso()]);
    return !had;
  });
}

export function interested(eventId) {
  return all(
    `SELECT u.id, u.first_name, u.last_name, u.display_name, u.aircraft, u.home_base
       FROM flyin_interest i JOIN users u ON u.id = i.user_id
      WHERE i.event_id = ? AND u.status = 'active'
      ORDER BY i.created_at`,
    [eventId]
  );
}

/* ------------------------------------------------------------------- chat */

export function comments(eventId) {
  return all(
    `SELECT c.id, c.body, c.created_at, c.user_id, u.first_name, u.last_name, u.display_name, u.avatar_path
       FROM flyin_comments c LEFT JOIN users u ON u.id = c.user_id
      WHERE c.event_id = ? ORDER BY c.id`,
    [eventId]
  );
}

/** The last few messages for each listed event, for the chat panels on the calendar page. */
export function recentComments(eventIds, perEvent = 4) {
  const out = new Map();
  if (!eventIds.length) return out;
  const rows = all(
    `SELECT c.id, c.event_id, c.body, c.created_at, c.user_id, u.first_name, u.last_name, u.display_name
       FROM flyin_comments c LEFT JOIN users u ON u.id = c.user_id
      WHERE c.event_id IN (${eventIds.map(() => '?').join(',')})
      ORDER BY c.id DESC`,
    eventIds
  );
  for (const r of rows) {
    const list = out.get(r.event_id) ?? [];
    if (list.length < perEvent) list.unshift(r);
    out.set(r.event_id, list);
  }
  return out;
}

export function addComment(eventId, userId, body) {
  run('INSERT INTO flyin_comments (event_id, user_id, body, created_at) VALUES (?, ?, ?, ?)', [eventId, userId, body, nowIso()]);
}

export function getComment(id) {
  return get('SELECT * FROM flyin_comments WHERE id = ?', [Number(id)]) ?? null;
}

export function deleteComment(id) {
  run('DELETE FROM flyin_comments WHERE id = ?', [Number(id)]);
}

/* ------------------------------------------------------------------ feeds */

export function listFeeds() {
  return all(
    `SELECT f.*, (SELECT COUNT(*) FROM flyin_events e WHERE e.feed_id = f.id) AS event_count
       FROM flyin_feeds f ORDER BY f.name COLLATE NOCASE`
  );
}

export function getFeed(id) {
  return get('SELECT * FROM flyin_feeds WHERE id = ?', [Number(id)]) ?? null;
}

export function addFeed({ name, url, keywords }, user) {
  const info = run('INSERT INTO flyin_feeds (name, url, keywords, created_by, created_at) VALUES (?, ?, ?, ?, ?)', [
    name,
    url,
    keywords,
    user.id,
    nowIso(),
  ]);
  return Number(info.lastInsertRowid);
}

export function setFeedActive(id, active) {
  run('UPDATE flyin_feeds SET active = ? WHERE id = ?', [active ? 1 : 0, Number(id)]);
}

/** Removes a feed and every event that came from it (and their chat). */
export function deleteFeed(id) {
  run('DELETE FROM flyin_feeds WHERE id = ?', [Number(id)]);
}

export function recordFeedRun(id, { status, count }) {
  run('UPDATE flyin_feeds SET last_fetched_at = ?, last_status = ?, last_count = ? WHERE id = ?', [nowIso(), status, count, id]);
}

/**
 * Adds or refreshes one event found in a feed, keyed by the feed's own UID.
 * An event somebody hid stays hidden; its chat is kept. One the site could not
 * place (`ev.unplaced`) arrives hidden for an editor to look at, and comes out
 * by itself if a later read can place it. Once an editor has shown it, it
 * stays shown.
 */
export function upsertFromFeed(feedId, ev) {
  const ts = nowIso();
  const reason = ev.unplaced ? 'unplaced' : null;
  run(
    `INSERT INTO flyin_events (source, feed_id, external_uid, title, starts_at, ends_at, all_day, airport, location, url, details, distance_mi, hidden, hide_reason, created_at, updated_at)
     VALUES ('feed', ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
     ON CONFLICT (feed_id, external_uid) WHERE feed_id IS NOT NULL DO UPDATE SET
       title = excluded.title, starts_at = excluded.starts_at, ends_at = excluded.ends_at, all_day = excluded.all_day,
       airport = COALESCE(excluded.airport, flyin_events.airport), location = excluded.location,
       url = excluded.url, details = excluded.details,
       distance_mi = COALESCE(excluded.distance_mi, flyin_events.distance_mi),
       hidden = CASE WHEN flyin_events.hide_reason = 'unplaced' AND excluded.hide_reason IS NULL THEN 0 ELSE flyin_events.hidden END,
       hide_reason = CASE WHEN flyin_events.hide_reason = 'unplaced' AND excluded.hide_reason IS NULL THEN NULL ELSE flyin_events.hide_reason END,
       updated_at = excluded.updated_at`,
    [feedId, ev.uid, ev.title, ev.starts_at, ev.ends_at, ev.all_day ? 1 : 0, ev.airport, ev.location, ev.url, ev.details, ev.distance_mi ?? null, reason ? 1 : 0, reason, ts, ts]
  );
}

/** Feed events that have disappeared from the feed and nobody has talked about or signed up for. */
export function pruneFeed(feedId, keepUids) {
  const rows = all(
    `SELECT e.id, e.external_uid FROM flyin_events e
      WHERE e.feed_id = ? AND e.starts_at >= ?
        AND NOT EXISTS (SELECT 1 FROM flyin_comments c WHERE c.event_id = e.id)
        AND NOT EXISTS (SELECT 1 FROM flyin_interest i WHERE i.event_id = e.id)`,
    [feedId, nowIso()]
  );
  let removed = 0;
  for (const r of rows) {
    if (!keepUids.has(r.external_uid)) {
      run('DELETE FROM flyin_events WHERE id = ?', [r.id]);
      removed++;
    }
  }
  return removed;
}
