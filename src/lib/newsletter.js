import config from '../config.js';
import { all, get, run, nowIso, transaction } from '../db/index.js';
import * as Users from '../models/users.js';
import * as Flyins from '../models/flyins.js';
import { absoluteUrl } from '../middleware/base-path.js';
import { SITE_UPDATES } from '../content/site-updates.js';
import { sendMail, boardAlertEmail, newsletterEmail } from './mailer.js';
import { escapeMarkdown } from './markdown.js';
import { unsubscribeUrl, unsubscribeHeaders } from './unsubscribe.js';
import { mapUrl } from '../views/filters.js';
import { whenOf, whereOf, rainDateText, localDayAt } from './event-format.js';
import { TZ, toLocalDateInput, zonedToUtc } from './localtime.js';

/**
 * The monthly newsletter.
 *
 *   last night of the month   the site drafts next month's newsletter (21:00 chapter
 *                             time) and tells the President it is ready
 *   whenever they are ready   the President edits it and approves it, and it goes at once to
 *                             every active member who has the newsletter switched on
 *
 * If it is still waiting REMIND_DAYS later, the President gets one reminder, in the morning.
 *
 * It is NEVER sent without the President's approval, and not while the placeholder
 * for their message is still in it. A draft nobody approved is set aside when the
 * next one is made; what it covered is picked up by the new one.
 *
 * If the server was down or paused on the night, the draft is made as soon as it is
 * back, up to CATCH_UP_DAYS later. After that an administrator can still start it
 * from the Automation page.
 */
const CATCH_UP_DAYS = 7;
/** How far back "what's new" can reach when earlier newsletters were not sent. */
const MAX_LOOKBACK_DAYS = 62;
const MAX_ITEMS = 10;
const REMIND_DAYS = 3;
const DAY = 86_400_000;

export const STATUS_LABELS = {
  draft: 'Needs approval',
  approved: 'Approved',
  sending: 'Sending',
  sent: 'Sent',
  cancelled: 'Not sent',
};

const PLACEHOLDER_MARK = 'Replace this with your message';
export const MESSAGE_PLACEHOLDER = `${PLACEHOLDER_MARK} to members: a few lines on how the month went, a thank-you, something to look forward to.`;
export const hasPlaceholder = (message) => String(message ?? '').replace(/\s+/g, ' ').includes(PLACEHOLDER_MARK);

/* ----------------------------------------------------------------- months */

const pad = (n) => String(n).padStart(2, '0');
/** '2027-01' moved by `by` months. */
function shiftMonth(key, by) {
  const [y, m] = key.split('-').map(Number);
  const d = new Date(Date.UTC(y, m - 1 + by, 1));
  return `${d.getUTCFullYear()}-${pad(d.getUTCMonth() + 1)}`;
}
const monthOf = (instant) => toLocalDateInput(instant).slice(0, 7);
function monthStart(key) {
  const [y, m] = key.split('-').map(Number);
  return zonedToUtc(y, m, 1);
}
export function monthLabel(key, options = { month: 'long', year: 'numeric' }) {
  const [y, m] = key.split('-').map(Number);
  return new Intl.DateTimeFormat('en-US', { timeZone: 'UTC', ...options }).format(new Date(Date.UTC(y, m - 1, 1)));
}

/** When the newsletter for a month is drafted: the last evening of the month before. */
export function draftAtFor(key) {
  const [y, m] = key.split('-').map(Number);
  const last = new Date(Date.UTC(y, m - 1, 0));
  return zonedToUtc(last.getUTCFullYear(), last.getUTCMonth() + 1, last.getUTCDate(), config.scheduler.newsletterHour);
}

/** The next newsletter the schedule will draft: `{ key, label, at }`. */
export function nextDraft({ now = new Date() } = {}) {
  const key = shiftMonth(monthOf(now), draftAtFor(shiftMonth(monthOf(now), 1)) > now ? 1 : 2);
  return { key, label: monthLabel(key), at: draftAtFor(key).toISOString() };
}

/* ----------------------------------------------------------------- lookup */

const decorate = (n) => n && { ...n, monthLabel: monthLabel(n.month_key) };

export function getNewsletter(id) {
  if (!Number.isInteger(Number(id))) return null;
  return decorate(get('SELECT * FROM newsletters WHERE id = ?', [Number(id)])) ?? null;
}
export const getByMonth = (key) => decorate(get('SELECT * FROM newsletters WHERE month_key = ?', [key])) ?? null;
export const listRecent = (limit = 12) =>
  all('SELECT * FROM newsletters ORDER BY month_key DESC LIMIT ?', [limit]).map(decorate);
export const listAwaitingApproval = () =>
  all("SELECT * FROM newsletters WHERE status = 'draft' ORDER BY month_key").map(decorate);
export const listLog = (id) =>
  all('SELECT * FROM newsletter_events WHERE newsletter_id = ? ORDER BY id DESC', [Number(id)]);

/**
 * The one an administrator can run by hand: this month's or, from the last evening of
 * the month, next month's. `existing` is set when it is already there (delete it to run
 * it again). Next month's is not offered early: it would take the place of the
 * scheduled one with its news cut short.
 */
export function runnable({ now = new Date() } = {}) {
  const thisMonth = monthOf(now);
  const next = shiftMonth(thisMonth, 1);
  const key = draftAtFor(next) <= now ? next : thisMonth;
  return { key, label: monthLabel(key), existing: getByMonth(key) };
}

function actorLabel(user) {
  if (!user) return 'The site';
  const office = user.board_role ? ` (${Users.BOARD_ROLES[user.board_role]})` : '';
  return `${Users.displayName(user)}${office}`;
}

function log(id, action, user = null, detail = null) {
  run(
    'INSERT INTO newsletter_events (newsletter_id, action, actor_id, actor_label, detail, created_at) VALUES (?, ?, ?, ?, ?, ?)',
    [id, action, user?.id ?? null, actorLabel(user), detail, nowIso()]
  );
}

/* --------------------------------------------------------------- sections */

/*
 * Two rules for every section. Nothing to say means null, never a filler line, so the
 * section disappears from the email. And nothing appears in two newsletters: "what's
 * new" starts where the last one SENT stopped, and looks ahead only within the month.
 * No stock sentences either: they would be the same every month.
 */

/**
 * The sections the site writes, in the order they appear after the President's
 * message. `column` is where each is kept; an empty one is left out of the email.
 */
export const SECTIONS = [
  { column: 'welcome', heading: 'Welcome aboard', hint: 'Members who joined through the website since the last newsletter. Add anyone you invited yourself.' },
  { column: 'coming_up', heading: 'Coming up', inMonth: true, hint: 'From the events calendar.' },
  { column: 'flyouts', heading: 'Fly-outs', inMonth: true, hint: 'From the fly-outs calendar: the ones members are interested in first, then the soonest.' },
  { column: 'updates', heading: 'From the builds and the blog', hint: 'New build log entries, projects and blog posts.' },
  { column: 'tools', heading: 'New in the Tool Locker', hint: 'Tools listed since the last newsletter.' },
  { column: 'website', heading: 'New on the website', hint: 'Changes members would notice.' },
];
const COLUMNS = SECTIONS.map((s) => s.column);
const headingOf = (s, key) => (s.inMonth ? `${s.heading} in ${monthLabel(key, { month: 'long' })}` : s.heading);

const mdLink = (text, path) => `[${escapeMarkdown(text)}](${absoluteUrl(path)})`;
/** A summary as one line of plain text. Saved summaries can hold HTML entities (see excerpt()). */
const ENTITIES = { '&lt;': '<', '&gt;': '>', '&quot;': '"', '&#39;': "'", '&amp;': '&' };
function sentence(text, length = 180) {
  const s = String(text).replace(/&(?:lt|gt|quot|#39|amp);/g, (e) => ENTITIES[e]).replace(/\s+/g, ' ').trim();
  return escapeMarkdown(s.length <= length ? s : `${s.slice(0, s.lastIndexOf(' ', length) || length)}…`);
}
const more = (total, path) => (total > MAX_ITEMS ? [`- [...and ${total - MAX_ITEMS} more](${absoluteUrl(path)})`] : []);

/** " (Name)", linked to the member's card in the directory, which lists active members only. */
function who(row) {
  if (!row.first_name) return '';
  const name = Users.displayName(row);
  return ` (${row.member_status === 'active' ? mdLink(name, `/members/directory#member-${row.member_id}`) : escapeMarkdown(name)})`;
}

/**
 * People whose request to join was approved and who have set up their account, each
 * welcomed once. Somebody approved in one period who signs up in the next is welcomed
 * in the next. Accounts loaded from the chapter's old contact list are not new
 * members and have no such request, so they never appear.
 */
function welcome(now, from) {
  const done = new Set(all("SELECT welcome_ids FROM newsletters WHERE status = 'sent'").flatMap((n) => JSON.parse(n.welcome_ids)));
  const people = all(
    `SELECT DISTINCT u.id, u.first_name, u.last_name, u.display_name, u.aircraft
       FROM membership_applications a JOIN users u ON u.id = a.user_id
      WHERE a.status = 'approved' AND a.reviewed_at > ? AND a.reviewed_at <= ?
        AND (a.reviewed_at > ? OR u.password_set_at > ?)
        AND u.status = 'active' AND u.created_at >= a.created_at
      ORDER BY a.reviewed_at`,
    [new Date(now.getTime() - MAX_LOOKBACK_DAYS * DAY).toISOString(), now.toISOString(), from, from]
  ).filter((u) => !done.has(u.id));
  const line = (u) => `- **${mdLink(Users.displayName(u), `/members/directory#member-${u.id}`)}**${u.aircraft ? `: ${sentence(u.aircraft, 100)}` : ''}`;
  return {
    ids: people.map((u) => u.id),
    md: people.length ? people.map(line).join('\n') : null,
  };
}

/** Fly-outs in the month. When there are many, the ones members said they'd go to come first. */
function flyouts(key, now) {
  const from = new Date(Math.max(monthStart(key).getTime(), now.getTime())).toISOString();
  const found = Flyins.listForApi(from, monthStart(shiftMonth(key, 1)).toISOString()).filter((e) => !e.hidden);
  if (!found.length) return null;
  const chosen = new Set([...found].sort((a, b) => b.interest_count - a.interest_count).slice(0, MAX_ITEMS));
  const line = (e) => {
    const where = e.location || e.airport;
    return [
      `- **${mdLink(e.title, `/members/flyins/${e.id}`)}**: ${whenOf(e).long}${where ? `, ${escapeMarkdown(where)}` : ''}.`,
      e.interest_count ? `${e.interest_count} member${e.interest_count === 1 ? '' : 's'} would go.` : '',
    ].filter(Boolean).join(' ');
  };
  return [...found.filter((e) => chosen.has(e)).map(line), ...more(found.length, '/members/flyins')].join('\n');
}

/** Tools listed in the period. */
function tools(from, to) {
  const found = all(
    `SELECT t.id, t.name, u.id AS member_id, u.status AS member_status, u.first_name, u.last_name, u.display_name
       FROM tools t JOIN users u ON u.id = t.owner_id
      WHERE t.created_at > ? AND t.created_at <= ? AND u.status = 'active' ORDER BY t.created_at DESC`,
    [from, to]
  );
  if (!found.length) return null;
  return [
    ...found.slice(0, MAX_ITEMS).map((t) => `- **${mdLink(t.name, `/members/locker/${t.id}`)}**${who(t)}`),
    ...more(found.length, '/members/locker'),
  ].join('\n');
}

/** Chapter events in the month, leaving out any already over when it is drafted part-way through. */
function comingUp(key, now) {
  const from = new Date(Math.max(monthStart(key).getTime(), now.getTime()));
  const events = all(
    `SELECT * FROM events WHERE status = 'published' AND starts_at >= ? AND starts_at < ? ORDER BY starts_at`,
    [from.toISOString(), monthStart(shiftMonth(key, 1)).toISOString()]
  );
  if (!events.length) return null;
  const items = events.map((e) => {
    const rain = rainDateText(e);
    return [
      `- **${mdLink(e.title, `/events/${e.slug}`)}**: ${[whenOf(e).long, escapeMarkdown(whereOf(e))].filter(Boolean).join(', ')}.`,
      e.summary ? sentence(e.summary) : '',
      rain ? `Rain date: ${rain}.` : '',
      e.latitude != null && e.longitude != null && mapUrl(e) ? `${mdLink('Directions', `/events/${e.slug}/directions`)}.` : '',
    ].filter(Boolean).join(' ');
  });
  return items.join('\n');
}

/**
 * Build log entries, new projects and blog posts since the last newsletter.
 * An entry counts if it was written or is dated in the period: people often log
 * last weekend's work a few days late.
 */
function updates(from, to) {
  const range = [from, to];
  const entries = all(
    `SELECT x.id AS entry_id, x.title, x.created_at, u.id AS member_id, u.status AS member_status, b.id AS build_id, b.title AS build_title, b.slug, b.created_at AS build_created,
            u.first_name, u.last_name, u.display_name
       FROM build_updates x JOIN builds b ON b.id = x.build_id JOIN users u ON u.id = b.owner_id
      WHERE x.status = 'published' AND x.posted_at <= ?
        AND ((x.created_at > ? AND x.created_at <= ?) OR (x.posted_at > ? AND x.posted_at <= ?))
      ORDER BY x.posted_at, x.id`,
    [to, ...range, ...range]
  );
  const fresh = all(
    `SELECT b.id AS build_id, b.title AS build_title, b.slug, b.created_at AS build_created, u.id AS member_id, u.status AS member_status, u.first_name, u.last_name, u.display_name
       FROM builds b JOIN users u ON u.id = b.owner_id WHERE b.created_at > ? AND b.created_at <= ? ORDER BY b.created_at`,
    range
  );
  const builds = new Map();
  for (const row of [...fresh, ...entries]) {
    if (!builds.has(row.build_id)) builds.set(row.build_id, { ...row, isNew: row.build_created > from, entries: [] });
    if (row.entry_id) builds.get(row.build_id).entries.push(row);
  }
  // Meeting notices are posted to the blog by the site itself; members have had those.
  const posts = all(
    `SELECT p.slug, p.title, p.summary, u.id AS member_id, u.status AS member_status, u.first_name, u.last_name, u.display_name
       FROM posts p LEFT JOIN users u ON u.id = p.author_id
      WHERE p.status = 'published' AND p.published_at > ? AND p.published_at <= ?
        AND NOT EXISTS (SELECT 1 FROM post_tags t WHERE t.post_id = p.id AND t.tag = 'meeting-notice')
      ORDER BY p.published_at DESC`,
    range
  );
  if (!builds.size && !posts.length) return null;
  const buildLine = (b) => {
    const page = `/builds/${b.slug}`;
    const latest = b.entries.slice(-3).map((e) => mdLink(e.title.trim().replace(/[.;]+$/, ''), `${page}#entry-${e.entry_id}`));
    if (b.entries.length > 3) latest.push(`and ${mdLink(`${b.entries.length - 3} earlier`, page)}`);
    const news = [b.isNew ? 'new project' : '', latest.join('; ')].filter(Boolean).join('. ');
    return `- **${mdLink(b.build_title, page)}**${who(b)}: ${news}`;
  };
  return [
    ...(builds.size ? [`**${mdLink('On the bench', '/builds')}**`, '', ...[...builds.values()].slice(0, MAX_ITEMS).map(buildLine), ...more(builds.size, '/builds'), ''] : []),
    ...(posts.length
      ? [
          `**${mdLink('On the blog', '/members/blog')}**`,
          '',
          ...posts.slice(0, MAX_ITEMS).map((p) => `- **${mdLink(p.title, `/members/blog/${p.slug}`)}**${who(p)}${p.summary ? `: ${sentence(p.summary)}` : ''}`),
          ...more(posts.length, '/members/blog'),
        ]
      : []),
  ].join('\n').trim();
}

/** Changes to the site not yet in a newsletter that was sent. Null when there are none. */
function website(now, list, since) {
  const sent = new Set(all("SELECT website_ids FROM newsletters WHERE status = 'sent'").flatMap((n) => JSON.parse(n.website_ids)));
  const today = toLocalDateInput(now);
  const oldest = toLocalDateInput(since);
  const items = list.filter((u) => u.date >= oldest && u.date <= today && !sent.has(u.id));
  return {
    ids: items.map((u) => u.id),
    md: items.length ? items.map((u) => `- **${u.path ? mdLink(u.title, u.path) : escapeMarkdown(u.title)}**: ${escapeMarkdown(u.text)}`).join('\n') : null,
  };
}

/*
 * Sub-headings inside a section are bold lines, not markdown headings: the rich-text
 * editor has no headings below the first level and would flatten them on the first save.
 */

/** Everything the site can write for itself, as it stands `now`. */
function gather(key, now, siteUpdates) {
  const lastSent = get("SELECT MAX(covers_to) AS at FROM newsletters WHERE status = 'sent'")?.at;
  // First one ever: the calendar month just ending (or, started by hand, the last one).
  const from = lastSent ?? monthStart(shiftMonth(key, -1)).toISOString();
  const floor = new Date(now.getTime() - MAX_LOOKBACK_DAYS * DAY).toISOString();
  const coversFrom = from > floor ? from : floor;
  const to = now.toISOString();
  // Website entries are dated when written but appear when deployed, so a late one is still
  // picked up (once: each is remembered). The first newsletter has nothing to catch up on.
  const site = website(now, siteUpdates, lastSent ? floor : coversFrom);
  const people = welcome(now, coversFrom);
  return {
    welcome: people.md,
    coming_up: comingUp(key, now),
    flyouts: flyouts(key, now),
    updates: updates(coversFrom, to),
    tools: tools(coversFrom, to),
    website: site.md,
    welcome_ids: JSON.stringify(people.ids),
    website_ids: JSON.stringify(site.ids),
    covers_from: coversFrom,
    covers_to: to,
  };
}

/** The sections after the President's message, in order, with the empty ones left out. */
export const sectionsOf = (n) =>
  SECTIONS.map((s) => ({ heading: headingOf(s, n.month_key), md: n[s.column] })).filter((s) => s.md?.trim());

/** All of them, for the editing page. */
export const fieldsOf = (n) => SECTIONS.map((s) => ({ column: s.column, heading: headingOf(s, n.month_key), hint: s.hint }));

/* ---------------------------------------------------------------- drafting */

/** Emails whoever holds the President's seat. False when nobody active does. */
async function tellPresident(n, { subject, heading, lines }) {
  const president = Users.listBoard().find(Users.canApproveNewsletter);
  if (!president) return false;
  await sendMail({
    to: president.email,
    ...boardAlertEmail({
      name: president.first_name,
      subject,
      eyebrow: 'Needs your approval',
      heading,
      lines,
      buttonLabel: 'Open the newsletter',
      link: absoluteUrl(`/members/newsletters/${n.id}`),
      office: Users.BOARD_ROLES.president,
    }),
  });
  return true;
}

/** One reminder, the third morning after it was drafted, if it is still waiting. */
async function remind(now) {
  const reminded = [];
  for (const n of listAwaitingApproval()) {
    if (n.reminded_at || now < localDayAt({ starts_at: n.created_at }, -REMIND_DAYS)) continue;
    const told = await tellPresident(n, {
      subject: `Reminder: the ${n.monthLabel} newsletter is waiting for you`,
      heading: `The ${n.monthLabel} newsletter is still waiting`,
      lines: [
        'It has not gone to members yet, and it will not until you approve it.',
        'Add your message, check the rest and send it, or skip this month. This is the only reminder.',
      ],
    });
    if (!told) continue;
    run('UPDATE newsletters SET reminded_at = ? WHERE id = ?', [now.toISOString(), n.id]);
    log(n.id, 'reminded');
    reminded.push(n.id);
  }
  return reminded;
}

/** Makes the draft for a month and tells the President. Null if that month already has one. */
export async function createDraft(key, { now = new Date(), user = null, siteUpdates = SITE_UPDATES } = {}) {
  const g = gather(key, now, siteUpdates);
  const ts = nowIso();
  const label = monthLabel(key);
  const id = transaction(() => {
    const info = run(
      `INSERT OR IGNORE INTO newsletters (month_key, subject, message, created_at, updated_at, ${Object.keys(g).join(', ')})
       VALUES (?, ?, ?, ?, ?, ${Object.keys(g).map(() => '?').join(', ')})`,
      [key, `EAA Chapter 1699 newsletter: ${label}`, MESSAGE_PLACEHOLDER, now.toISOString(), ts, ...Object.values(g)]
    );
    if (Number(info.changes) === 0) return null;
    const newId = Number(info.lastInsertRowid);
    log(newId, 'drafted', user);
    // An older draft is out of date now. Its wording stays readable on its page.
    for (const old of all("SELECT id FROM newsletters WHERE status = 'draft' AND month_key < ?", [key])) {
      run("UPDATE newsletters SET status = 'cancelled', revision = revision + 1, updated_at = ? WHERE id = ?", [ts, old.id]);
      log(old.id, 'cancelled', null, `Not approved before the ${label} newsletter was drafted.`);
    }
    return newId;
  });
  if (!id) return null;

  await tellPresident(getNewsletter(id), {
    subject: `Newsletter to approve: ${label}`,
    heading: `The ${label} newsletter is ready for you`,
    lines: [
      'The site has drafted it: what is coming up, news from the builds and the blog, and anything else new since the last one.',
      'Add your message at the top, change whatever you like, and email yourself a copy to see how it looks. It goes to members when you approve it, and not before.',
    ],
  });
  return getNewsletter(id);
}

/* ----------------------------------------------------------------- editing */

const OPEN = ['draft', 'approved'];
const STALE = 'Somebody else changed this newsletter while you had it open. Your version is below; open the page again to see theirs before saving.';

/** An unsent newsletter at the revision the person was looking at, or the reason it cannot be changed. */
function openFor(id, revision) {
  const n = getNewsletter(id);
  if (!n || !OPEN.includes(n.status)) return { reason: 'This newsletter can no longer be changed.' };
  if (Number(revision) !== n.revision) return { reason: STALE, stale: true };
  return { n };
}

const BACK_TO_DRAFT = "status = 'draft', approved_by = NULL, approved_label = NULL, approved_at = NULL, revision = revision + 1, updated_at = ?";

/** Saves the wording. Saving an approved one (held by a pause) puts it back to draft. */
export function edit(id, fields, revision, user, { via = null } = {}) {
  return transaction(() => {
    const { n, ...refused } = openFor(id, revision);
    if (!n) return { ok: false, ...refused };
    const columns = ['subject', 'message', ...COLUMNS];
    const withdrew = n.status === 'approved';
    if (!withdrew && columns.every((c) => (fields[c] ?? null) === (n[c] ?? null))) return { ok: true, withdrew, newsletter: n };
    run(`UPDATE newsletters SET ${columns.map((c) => `${c} = ?`).join(', ')}, ${BACK_TO_DRAFT} WHERE id = ?`, [
      ...columns.map((c) => fields[c] ?? null),
      nowIso(),
      n.id,
    ]);
    log(n.id, 'edited', user, [via, withdrew ? 'It had been approved, so it needs approving again.' : null].filter(Boolean).join(' ') || null);
    return { ok: true, withdrew, newsletter: getNewsletter(n.id) };
  });
}

/** Writes the automatic sections afresh from the site as it is now. The message and subject stay. */
export function refresh(id, revision, user, { now = new Date(), siteUpdates = SITE_UPDATES } = {}) {
  return transaction(() => {
    const { n, ...refused } = openFor(id, revision);
    if (!n) return { ok: false, ...refused };
    const g = gather(n.month_key, now, siteUpdates);
    run(`UPDATE newsletters SET ${Object.keys(g).map((c) => `${c} = ?`).join(', ')}, ${BACK_TO_DRAFT} WHERE id = ?`, [...Object.values(g), nowIso(), n.id]);
    log(n.id, 'refreshed', user);
    return { ok: true };
  });
}

export function cancel(id, user) {
  const info = run("UPDATE newsletters SET status = 'cancelled', revision = revision + 1, updated_at = ? WHERE id = ? AND status IN ('draft', 'approved')", [nowIso(), Number(id)]);
  if (Number(info.changes) === 0) return false;
  log(Number(id), 'cancelled', user);
  return true;
}

const deletedKey = (month) => `newsletter_deleted:${month}`;
const wasDeleted = (month) => Boolean(get('SELECT 1 AS x FROM app_state WHERE key = ?', [deletedKey(month)]));
export const canDelete = (n) => ['draft', 'approved', 'cancelled'].includes(n.status);

/**
 * Removes a newsletter that was never sent, wording and history included. The month is
 * remembered, so the schedule does not draft it again a few minutes later; running it
 * by hand still works.
 */
export function remove(id) {
  return transaction(() => {
    const n = getNewsletter(id);
    if (!n || !canDelete(n)) return false;
    run('DELETE FROM newsletters WHERE id = ?', [n.id]);
    run(
      `INSERT INTO app_state (key, value, updated_at) VALUES (?, '1', ?)
       ON CONFLICT(key) DO UPDATE SET updated_at = excluded.updated_at`,
      [deletedKey(n.month_key), nowIso()]
    );
    return true;
  });
}

/** Records the President's approval of exactly this revision. Sending is separate: see sendApproved(). */
export function approve(id, revision, user, { via = null } = {}) {
  if (!Users.canApproveNewsletter(user)) return { ok: false, reason: 'Only the President can approve the newsletter.' };
  return transaction(() => {
    const { n, ...refused } = openFor(id, revision);
    if (!n) return { ok: false, ...refused };
    if (n.status !== 'draft') return { ok: false, reason: 'This newsletter is already approved.' };
    if (hasPlaceholder(n.message)) {
      return { ok: false, field: 'message', reason: 'Write your message first, or clear it to send without one. The placeholder is still there.' };
    }
    if (!n.message?.trim() && !sectionsOf(n).length) return { ok: false, reason: 'There is nothing in this newsletter to send.' };
    const ts = nowIso();
    run(
      "UPDATE newsletters SET status = 'approved', approved_by = ?, approved_label = ?, approved_at = ?, revision = revision + 1, updated_at = ? WHERE id = ?",
      [user.id, actorLabel(user), ts, ts, n.id]
    );
    log(n.id, 'approved', user, via);
    return { ok: true };
  });
}

/* ----------------------------------------------------------------- sending */

/** The members it would reach now: active, and the newsletter not switched off. */
export const audience = () => Users.mailRecipients('mail_newsletter');

function mailFor(n, user) {
  return {
    to: user.email,
    headers: unsubscribeHeaders(user.id, 'newsletter'),
    ...newsletterEmail({
      name: user.first_name,
      subject: n.subject,
      monthLabel: n.monthLabel,
      message: n.message,
      sections: sectionsOf(n),
      unsubscribeLink: unsubscribeUrl(user.id, 'newsletter'),
      accountLink: absoluteUrl('/members/account'),
    }),
  };
}

/** A copy for one person to read before approving. Not recorded as a send. */
export async function sendSample(n, user) {
  const mail = mailFor(n, user);
  await sendMail({ ...mail, subject: `[SAMPLE] ${mail.subject}` });
}

/** Sends every approved newsletter: at once on approval, or from the tick after a pause. */
export async function sendApproved() {
  const sent = [];
  for (const { id } of all("SELECT id FROM newsletters WHERE status = 'approved'")) {
    // Claim it first, so a second tick or process cannot send it again.
    const claim = run("UPDATE newsletters SET status = 'sending', updated_at = ? WHERE id = ? AND status = 'approved'", [nowIso(), id]);
    if (Number(claim.changes) === 0) continue;
    const n = getNewsletter(id);
    const recipients = audience();
    for (const user of recipients) await sendMail(mailFor(n, user));
    run("UPDATE newsletters SET status = 'sent', sent_at = ?, recipients = ?, updated_at = ? WHERE id = ?", [nowIso(), recipients.length, nowIso(), id]);
    log(id, 'sent', null, `Emailed to ${recipients.length} member${recipients.length === 1 ? '' : 's'}.`);
    sent.push({ id, recipients: recipients.length });
    console.log(`[newsletter] sent ${n.month_key} to ${recipients.length} member${recipients.length === 1 ? '' : 's'}`);
  }
  return sent;
}

/* ---------------------------------------------------------------- the tick */

/** One pass: draft if the night has come, remind the President once, send anything approved while paused. `now` is a parameter for tests. */
export async function runNewsletter({ now = new Date(), siteUpdates = SITE_UPDATES } = {}) {
  const thisMonth = monthOf(now);
  const next = shiftMonth(thisMonth, 1);
  const key = draftAtFor(next) <= now ? next : thisMonth;
  let drafted = null;
  if (now.getTime() - draftAtFor(key).getTime() <= CATCH_UP_DAYS * DAY && !getByMonth(key) && !wasDeleted(key)) {
    drafted = await createDraft(key, { now, siteUpdates });
    if (drafted) console.log(`[newsletter] drafted ${key}`);
  }
  return { drafted: drafted?.id ?? null, reminded: await remind(now), sent: await sendApproved() };
}
