import { all, get, run, nowIso } from '../db/index.js';
import config from '../config.js';
import { findByEmail } from './users.js';
import { audit } from '../lib/audit.js';

/**
 * Who may reach the contact inbox.
 *
 * Every message that arrives, through the website form or by email to the
 * chapter's address, is screened here first:
 *
 *   - a blocked sender (an exact address, or a whole @domain) is dropped;
 *   - a sender who keeps sending, past INBOUND_MAX_PER_HOUR or _PER_DAY, is
 *     blocked automatically and dropped. Members are slowed down instead:
 *     their extra messages are dropped for the rest of the window, but they
 *     are never put on the list.
 *
 * Dropping is silent on purpose: the form says "sent" either way, and the
 * provider gets a 200, so a spammer learns nothing. Every arrival is logged in
 * inbound_events (sender, subject, outcome; never the text) so an editor can
 * see what was dropped and unblock a mistake.
 */

const HOUR = 60 * 60 * 1000;
const DAY = 24 * HOUR;
const KEEP_DAYS = 30;

export function normalize(address) {
  return String(address ?? '').trim().toLowerCase();
}

const ADDRESS_RE = /^[^\s@<>()",;]+@[a-z0-9-]+(\.[a-z0-9-]+)+$/;
const DOMAIN_RE = /^@[a-z0-9-]+(\.[a-z0-9-]+)+$/;

/** A blocklist entry as typed: "name@example.com" or "@example.com" (or "example.com"). */
export function parsePattern(raw) {
  let p = normalize(raw);
  if (!p) return null;
  if (!p.includes('@')) p = `@${p}`;
  if (ADDRESS_RE.test(p) || DOMAIN_RE.test(p)) return p;
  return null;
}

function domainOf(address) {
  const at = address.lastIndexOf('@');
  return at === -1 ? '' : address.slice(at + 1);
}

/** The entry that blocks this address, if any: the address itself, its domain, or a parent domain. */
export function findBlock(address) {
  const a = normalize(address);
  if (!a) return null;
  const parts = domainOf(a).split('.');
  const candidates = [a];
  for (let i = 0; i < parts.length - 1; i += 1) candidates.push(`@${parts.slice(i).join('.')}`);
  return get(
    `SELECT * FROM sender_blocklist WHERE pattern IN (${candidates.map(() => '?').join(',')})
      ORDER BY LENGTH(pattern) DESC LIMIT 1`,
    candidates
  );
}

export function listBlocks() {
  return all(
    `SELECT b.*, u.first_name, u.last_name
       FROM sender_blocklist b LEFT JOIN users u ON u.id = b.created_by
      ORDER BY b.created_at DESC`
  );
}

/** Adds an entry; returns it, or the existing one if the pattern is already there. */
export function addBlock(pattern, { reason = null, auto = false, userId = null } = {}) {
  run(
    `INSERT INTO sender_blocklist (pattern, reason, auto, created_by, created_at)
     VALUES (?, ?, ?, ?, ?) ON CONFLICT(pattern) DO NOTHING`,
    [pattern, reason ? String(reason).slice(0, 200) : null, auto ? 1 : 0, userId, nowIso()]
  );
  return get('SELECT * FROM sender_blocklist WHERE pattern = ?', [pattern]);
}

export function removeBlock(id) {
  const row = get('SELECT * FROM sender_blocklist WHERE id = ?', [Number(id)]);
  if (!row) return null;
  run('DELETE FROM sender_blocklist WHERE id = ?', [row.id]);
  // A fresh start: otherwise the messages that tripped the automatic block
  // would still be inside the window and block them again on the next one.
  if (!row.pattern.startsWith('@')) {
    run('DELETE FROM inbound_events WHERE sender = ? AND created_at >= ?', [
      row.pattern,
      new Date(Date.now() - DAY).toISOString(),
    ]);
  }
  return row;
}

export function recordEvent({ channel, sender, subject = null, outcome }) {
  run(
    'INSERT INTO inbound_events (channel, sender, subject, outcome, created_at) VALUES (?, ?, ?, ?, ?)',
    [channel, normalize(sender).slice(0, 254) || '(unknown)', subject ? String(subject).slice(0, 200) : null, outcome, nowIso()]
  );
  // Housekeeping, cheap with the index: nothing here is needed after a month.
  run('DELETE FROM inbound_events WHERE created_at < ?', [new Date(Date.now() - KEEP_DAYS * DAY).toISOString()]);
}

/** What arrived lately and was not let through, newest first, for the inbox page. */
export function recentDrops(limit = 30) {
  return all(
    `SELECT * FROM inbound_events WHERE outcome <> 'accepted' ORDER BY id DESC LIMIT ?`,
    [limit]
  );
}

function countSince(sender, ms) {
  return get('SELECT COUNT(*) AS n FROM inbound_events WHERE sender = ? AND created_at >= ?', [
    sender,
    new Date(Date.now() - ms).toISOString(),
  ]).n;
}

/** Plain-English reasons, for the inbox page. */
export const OUTCOMES = {
  accepted: 'Delivered to the inbox',
  blocked: 'Sender is blocked',
  auto_blocked: 'Kept sending; blocked automatically',
  slowed: 'Member sending too often; dropped for now',
  not_ours: 'Sent to an address we do not use',
  automated: 'Automatic mail (bounce, auto-reply or list)',
  failed_checks: 'Failed sender checks (SPF, DKIM, DMARC)',
  empty: 'No message text',
};

/**
 * Screens a sender before anything is stored. Returns { ok: true } to go
 * ahead (the caller records 'accepted' once it has stored the message), or
 * { ok: false, outcome } once the drop has been recorded.
 */
export function screen({ channel, sender, subject = null }) {
  const address = normalize(sender);
  const drop = (outcome) => {
    recordEvent({ channel, sender: address, subject, outcome });
    return { ok: false, outcome };
  };

  const block = findBlock(address);
  if (block) {
    run('UPDATE sender_blocklist SET hits = hits + 1, last_hit_at = ? WHERE id = ?', [nowIso(), block.id]);
    return drop('blocked');
  }

  const { maxPerHour, maxPerDay } = config.inbound;
  const lastHour = countSince(address, HOUR);
  const lastDay = countSince(address, DAY);
  if (lastHour >= maxPerHour || lastDay >= maxPerDay) {
    if (findByEmail(address)) return drop('slowed');
    const why = lastHour >= maxPerHour
      ? `${lastHour + 1} messages within an hour`
      : `${lastDay + 1} messages within a day`;
    const added = addBlock(address, { reason: `Automatic: ${why}`, auto: true });
    run('UPDATE sender_blocklist SET hits = hits + 1, last_hit_at = ? WHERE id = ?', [nowIso(), added.id]);
    audit(null, 'sender.blocked.auto', { entity: 'sender_blocklist', entityId: added.id, detail: `${address} (${channel}): ${why}` });
    return drop('auto_blocked');
  }
  return { ok: true };
}
