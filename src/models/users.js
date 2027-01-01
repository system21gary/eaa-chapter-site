import { all, get, run, nowIso, transaction } from '../db/index.js';
import { hashPassword } from '../lib/passwords.js';
import { createToken, hashToken, minutesFromNow, daysFromNow, isExpired } from '../lib/tokens.js';
import config from '../config.js';

/** Columns safe to hand to a template. Never includes password_hash. */
const PUBLIC_COLUMNS = `
  id, email, email_verified, first_name, last_name, display_name, phone,
  eaa_number, aircraft, home_base, bio, avatar_path, role, status,
  share_email, share_phone, accept_messages, cc_membership_requests, cc_contact_messages,
  board_role, mail_newsletter, mail_meeting_notices, mail_reminders, password_set_at, last_login_at, created_at, updated_at
`;

export function findById(id) {
  if (!Number.isInteger(Number(id))) return null;
  return get(`SELECT ${PUBLIC_COLUMNS} FROM users WHERE id = ?`, [Number(id)]) ?? null;
}

/** Includes the hash -- only for the login path. */
export function findForAuth(email) {
  return (
    get(
      `SELECT id, email, first_name, last_name, role, status, password_hash,
              failed_logins, locked_until
         FROM users WHERE email = ?`,
      [String(email ?? '').trim().toLowerCase()]
    ) ?? null
  );
}

export function findByEmail(email) {
  return (
    get(`SELECT ${PUBLIC_COLUMNS} FROM users WHERE email = ?`, [
      String(email ?? '').trim().toLowerCase(),
    ]) ?? null
  );
}

export function listMembers({ status = null, search = null } = {}) {
  const where = [];
  const params = [];
  if (status) {
    where.push('status = ?');
    params.push(status);
  }
  if (search) {
    where.push('(first_name LIKE ? OR last_name LIKE ? OR email LIKE ? OR aircraft LIKE ?)');
    const like = `%${String(search).replace(/[%_]/g, '')}%`;
    params.push(like, like, like, like);
  }
  return all(
    `SELECT ${PUBLIC_COLUMNS} FROM users
      ${where.length ? `WHERE ${where.join(' AND ')}` : ''}
      ORDER BY last_name COLLATE NOCASE, first_name COLLATE NOCASE`,
    params
  );
}

export function displayName(user) {
  if (!user) return 'Unknown';
  return user.display_name?.trim() || `${user.first_name} ${user.last_name}`.trim();
}

/**
 * Creates an account with **no password**. The member sets their own via a
 * one-time link, so no plaintext password is ever chosen by, transmitted to,
 * or known by an administrator.
 */
export function createUser({
  email,
  firstName,
  lastName,
  role = 'member',
  status = 'pending',
  phone = null,
  eaaNumber = null,
  aircraft = null,
  homeBase = null,
}) {
  const ts = nowIso();
  const info = run(
    `INSERT INTO users
       (email, first_name, last_name, role, status, phone, eaa_number, aircraft,
        home_base, created_at, updated_at)
     VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
    [
      String(email).trim().toLowerCase(),
      firstName,
      lastName,
      role,
      status,
      phone,
      eaaNumber,
      aircraft,
      homeBase,
      ts,
      ts,
    ]
  );
  return findById(Number(info.lastInsertRowid));
}

export function updateProfile(userId, fields) {
  const allowed = ['display_name', 'phone', 'eaa_number', 'aircraft', 'home_base', 'bio', 'share_email', 'share_phone', 'accept_messages'];
  const sets = [];
  const params = [];
  for (const key of allowed) {
    if (key in fields) {
      sets.push(`${key} = ?`);
      params.push(fields[key]);
    }
  }
  if (!sets.length) return findById(userId);
  sets.push('updated_at = ?');
  params.push(nowIso(), userId);
  run(`UPDATE users SET ${sets.join(', ')} WHERE id = ?`, params);
  return findById(userId);
}

export function setAvatar(userId, avatarPath) {
  run('UPDATE users SET avatar_path = ?, updated_at = ? WHERE id = ?', [
    avatarPath,
    nowIso(),
    userId,
  ]);
}

/**
 * An administrator correcting someone's details: a mistyped name or email.
 *
 * Changing the email has a security edge. If the old address was a typo, an
 * invitation or reset link may already be sitting in a stranger's inbox, and
 * that link would still let them set this account's password. So a change of
 * address voids every unused link for the account and every pending
 * invitation to the old address. Returns whether the email changed.
 */
export function adminUpdateDetails(userId, { firstName, lastName, email, phone, eaaNumber }) {
  const before = findById(userId);
  if (!before) return null;
  const newEmail = String(email).trim().toLowerCase();
  const emailChanged = newEmail !== String(before.email).toLowerCase();
  transaction(() => {
    run(
      `UPDATE users
          SET first_name = ?, last_name = ?, email = ?, phone = ?, eaa_number = ?,
              email_verified = CASE WHEN ? THEN 0 ELSE email_verified END,
              updated_at = ?
        WHERE id = ?`,
      [firstName, lastName, newEmail, phone, eaaNumber, emailChanged ? 1 : 0, nowIso(), userId]
    );
    if (emailChanged) {
      run('UPDATE password_reset_tokens SET used_at = ? WHERE user_id = ? AND used_at IS NULL', [nowIso(), userId]);
      run('DELETE FROM invites WHERE email = ? AND accepted_at IS NULL', [String(before.email).toLowerCase()]);
    }
  });
  return { emailChanged, before };
}

/** What would go with a member if they were removed, for the confirmation. */
export function memberFootprint(userId) {
  const n = (sql) => get(sql, [userId]).n;
  return {
    tools: n('SELECT COUNT(*) AS n FROM tools WHERE owner_id = ?'),
    builds: n('SELECT COUNT(*) AS n FROM builds WHERE owner_id = ?'),
    buildUpdates: n(
      'SELECT COUNT(*) AS n FROM build_updates x JOIN builds b ON b.id = x.build_id WHERE b.owner_id = ?'
    ),
    borrowRequests: n('SELECT COUNT(*) AS n FROM borrow_requests WHERE requester_id = ?'),
    comments: n('SELECT COUNT(*) AS n FROM comments WHERE user_id = ?'),
    posts: n('SELECT COUNT(*) AS n FROM posts WHERE author_id = ?'),
  };
}

/**
 * Removes a member for good.
 *
 * The database takes their tools, builds (with every log entry and photo),
 * borrow requests, comments and cheers with them, by its foreign keys. Blog
 * posts and the activity log stay, with no author. Pending invitations to
 * their address are deleted too: accepting one would otherwise quietly create
 * the account again.
 *
 * Returns the uploaded files that belonged to them, for the caller to delete
 * once the database change has committed.
 */
export function deleteMember(userId) {
  return transaction(() => {
    const user = findById(userId);
    if (!user) return null;
    const files = [
      ...all(
        `SELECT i.full_path, i.thumb_path FROM tool_images i
           JOIN tools t ON t.id = i.tool_id WHERE t.owner_id = ?`,
        [userId]
      ).flatMap((r) => [r.full_path, r.thumb_path]),
      ...all(
        `SELECT p.full_path, p.thumb_path FROM build_update_photos p
           JOIN build_updates x ON x.id = p.update_id
           JOIN builds b ON b.id = x.build_id WHERE b.owner_id = ?`,
        [userId]
      ).flatMap((r) => [r.full_path, r.thumb_path]),
      ...all('SELECT cover_path FROM builds WHERE owner_id = ?', [userId]).map((r) => r.cover_path),
      user.avatar_path,
    ].filter(Boolean);
    run('DELETE FROM invites WHERE email = ? AND accepted_at IS NULL', [String(user.email).toLowerCase()]);
    run('DELETE FROM users WHERE id = ?', [userId]);
    return { user, files };
  });
}

export function setRole(userId, role) {
  run('UPDATE users SET role = ?, updated_at = ? WHERE id = ?', [role, nowIso(), userId]);
  // Only editors and administrators are copied on inbound email, so a demotion
  // switches that off rather than leaving it to come back on a later promotion.
  if (role === 'member') {
    run('UPDATE users SET cc_membership_requests = 0, cc_contact_messages = 0 WHERE id = ?', [userId]);
  }
}

const CC_COLUMNS = { membership: 'cc_membership_requests', contact: 'cc_contact_messages' };

/**
 * Turns "copy this person on <membership|contact> emails" on or off. Only
 * editors and administrators can be copied; returns false for anyone else.
 */
export function setCc(userId, kind, on) {
  const column = CC_COLUMNS[kind];
  if (!column) throw new Error(`Unknown copy type: ${kind}`);
  const info = run(
    `UPDATE users SET ${column} = ?, updated_at = ? WHERE id = ? AND role IN ('editor', 'admin')`,
    [on ? 1 : 0, nowIso(), userId]
  );
  return Number(info.changes) > 0;
}

/** Addresses to copy on this kind of email: active editors and administrators switched on for it. */
export function ccRecipients(kind) {
  const column = CC_COLUMNS[kind];
  if (!column) return [];
  return all(
    `SELECT email FROM users WHERE status = 'active' AND role IN ('editor', 'admin') AND ${column} = 1 ORDER BY id`
  ).map((r) => r.email);
}

/**
 * Seats on the chapter board, in the order they are listed. The four named
 * offices have one holder each; any number of people can be a Board member.
 * Every seat counts as the board (isBoard): the board workspace, board-only
 * documents, adding and sending documents for review. Approving and publishing
 * stay with the offices named below.
 */
export const BOARD_ROLES = {
  president: 'President',
  vice_president: 'Vice President',
  secretary: 'Secretary',
  treasurer: 'Treasurer',
  board_member: 'Board member',
};

/** Seats that can be held by more than one person at a time. */
const SHARED_SEATS = ['board_member'];
export const isSharedSeat = (office) => SHARED_SEATS.includes(office);

/** Offices whose holders can approve documents and notices. */
const APPROVER_ROLES = ['president', 'vice_president'];

export const isBoard = (user) => Boolean(user?.board_role);
export const canApprove = (user) => APPROVER_ROLES.includes(user?.board_role);

/** Who can make an approved document visible to every member. */
export const canPublish = (user) => ['president', 'vice_president', 'secretary'].includes(user?.board_role);

/** Meeting notices can also be approved by the Secretary, who writes most of them. */
const NOTICE_APPROVER_ROLES = [...APPROVER_ROLES, 'secretary'];
export const canApproveNotice = (user) => NOTICE_APPROVER_ROLES.includes(user?.board_role);

/** The newsletter goes out over the President's signature, so only the President approves it. */
export const canApproveNewsletter = (user) => user?.board_role === 'president';
/** Administrators can help with the wording. */
export const canEditNewsletter = (user) => canApproveNewsletter(user) || user?.role === 'admin';

/**
 * Puts somebody in an office, or (with null) takes them out of one. A named
 * office has a single holder, so naming a new one releases the previous holder
 * in the same transaction (a Board member seat is shared and releases nobody).
 * Returns the person who was released, if any.
 */
export function setBoardRole(userId, office) {
  if (office !== null && !BOARD_ROLES[office]) throw new Error(`Unknown office: ${office}`);
  return transaction(() => {
    let released = null;
    if (office && !isSharedSeat(office)) {
      released = get('SELECT id FROM users WHERE board_role = ? AND id != ?', [office, userId]);
      if (released) {
        run('UPDATE users SET board_role = NULL, updated_at = ? WHERE id = ?', [nowIso(), released.id]);
      }
    }
    run('UPDATE users SET board_role = ?, updated_at = ? WHERE id = ?', [office, nowIso(), userId]);
    return released ? findById(released.id) : null;
  });
}

/** Active board, in office order (Board members last, by surname). */
export function listBoard() {
  return all(
    `SELECT ${PUBLIC_COLUMNS} FROM users WHERE board_role IS NOT NULL AND status = 'active'
      ORDER BY last_name COLLATE NOCASE, first_name COLLATE NOCASE`
  ).sort((a, b) => Object.keys(BOARD_ROLES).indexOf(a.board_role) - Object.keys(BOARD_ROLES).indexOf(b.board_role));
}

/** Optional mail categories a member can switch off, keyed by column. */
export const MAIL_PREFS = {
  mail_newsletter: { label: 'Chapter newsletter', hint: 'The monthly update: a word from the President, what is coming up, builds and blog news.' },
  mail_meeting_notices: { label: 'Meeting notices', hint: 'The notice with date, location, agenda and speaker, about ten days ahead.' },
  mail_reminders: { label: 'Reminders', hint: 'A short note before an event: the day before, and a week ahead for fly-ins and Young Eagles days. Also changes and cancellations.' },
};

export function setMailPrefs(userId, prefs) {
  const sets = Object.keys(MAIL_PREFS).map((k) => `${k} = ?`);
  const params = Object.keys(MAIL_PREFS).map((k) => (prefs[k] ? 1 : 0));
  run(`UPDATE users SET ${sets.join(', ')}, updated_at = ? WHERE id = ?`, [...params, nowIso(), userId]);
}

/** Switches one optional mail category on or off for a member. `column` is a MAIL_PREFS key. */
export function setMailPref(userId, column, on) {
  if (!MAIL_PREFS[column]) throw new Error(`Unknown mail preference: ${column}`);
  run(`UPDATE users SET ${column} = ?, updated_at = ? WHERE id = ?`, [on ? 1 : 0, nowIso(), userId]);
}

/**
 * Active members who have not opted out of a category. The scheduler uses
 * this, so an opt-out is honoured in one place.
 */
export function mailRecipients(pref) {
  if (!MAIL_PREFS[pref]) throw new Error(`Unknown mail preference: ${pref}`);
  return all(`SELECT id, email, first_name, last_name FROM users WHERE status = 'active' AND ${pref} = 1 ORDER BY id`);
}

export function setStatus(userId, status) {
  run('UPDATE users SET status = ?, updated_at = ? WHERE id = ?', [status, nowIso(), userId]);
}

/* ------------------------------------------------------ login bookkeeping */

export function recordFailedLogin(userId) {
  const row = get('SELECT failed_logins FROM users WHERE id = ?', [userId]);
  const attempts = (row?.failed_logins ?? 0) + 1;
  const lockUntil =
    attempts >= config.auth.maxFailedLogins ? minutesFromNow(config.auth.lockoutMinutes) : null;
  run('UPDATE users SET failed_logins = ?, locked_until = COALESCE(?, locked_until) WHERE id = ?', [
    attempts,
    lockUntil,
    userId,
  ]);
  return { attempts, lockedUntil: lockUntil };
}

export function recordSuccessfulLogin(userId) {
  run(
    'UPDATE users SET failed_logins = 0, locked_until = NULL, last_login_at = ? WHERE id = ?',
    [nowIso(), userId]
  );
}

export function isLockedOut(user) {
  return Boolean(user?.locked_until) && !isExpired(user.locked_until);
}

/* --------------------------------------------------- password reset flow */

/**
 * Issues a single-use reset token. Any previously outstanding token for the
 * account is invalidated first, so a stale link in an old inbox cannot be used
 * after a newer one is requested.
 */
export function createPasswordResetToken(userId, ip = null) {
  run('UPDATE password_reset_tokens SET used_at = ? WHERE user_id = ? AND used_at IS NULL', [
    nowIso(),
    userId,
  ]);
  const { raw, hash } = createToken(32);
  run(
    `INSERT INTO password_reset_tokens (user_id, token_hash, expires_at, requested_ip, created_at)
     VALUES (?, ?, ?, ?, ?)`,
    [userId, hash, minutesFromNow(config.auth.resetTokenTtlMinutes), ip, nowIso()]
  );
  return raw;
}

export function consumePasswordResetToken(rawToken) {
  const row = get(
    `SELECT id, user_id, expires_at, used_at FROM password_reset_tokens WHERE token_hash = ?`,
    [hashToken(rawToken)]
  );
  if (!row || row.used_at || isExpired(row.expires_at)) return null;
  run('UPDATE password_reset_tokens SET used_at = ? WHERE id = ?', [nowIso(), row.id]);
  return row.user_id;
}

/** Look up a token without spending it, so the reset form can be rendered. */
export function peekPasswordResetToken(rawToken) {
  const row = get(
    `SELECT user_id, expires_at, used_at FROM password_reset_tokens WHERE token_hash = ?`,
    [hashToken(rawToken)]
  );
  if (!row || row.used_at || isExpired(row.expires_at)) return null;
  return row.user_id;
}

export async function setPassword(userId, plaintext) {
  const hash = await hashPassword(plaintext);
  const ts = nowIso();
  run(
    `UPDATE users
        SET password_hash = ?, password_set_at = ?, updated_at = ?,
            failed_logins = 0, locked_until = NULL,
            status = CASE WHEN status = 'pending' THEN 'active' ELSE status END
      WHERE id = ?`,
    [hash, ts, ts, userId]
  );
  // The plaintext is never returned, logged, or retained beyond this call.
}

/* ---------------------------------------------------------------- invites */

export function createInvite({ email, role = 'member', invitedBy = null, note = null }) {
  const { raw, hash } = createToken(32);
  run(
    `INSERT INTO invites (email, token_hash, role, invited_by, note, expires_at, created_at)
     VALUES (?, ?, ?, ?, ?, ?, ?)`,
    [
      String(email).trim().toLowerCase(),
      hash,
      role,
      invitedBy,
      note,
      daysFromNow(config.auth.inviteTtlDays),
      nowIso(),
    ]
  );
  return raw;
}

export function consumeInvite(rawToken) {
  const row = get(
    'SELECT id, email, role, expires_at, accepted_at FROM invites WHERE token_hash = ?',
    [hashToken(rawToken)]
  );
  if (!row || row.accepted_at || isExpired(row.expires_at)) return null;
  run('UPDATE invites SET accepted_at = ? WHERE id = ?', [nowIso(), row.id]);
  return row;
}

export function pendingInvites() {
  return all(
    `SELECT i.id, i.email, i.role, i.note, i.expires_at, i.created_at,
            u.first_name AS by_first, u.last_name AS by_last
       FROM invites i
       LEFT JOIN users u ON u.id = i.invited_by
      WHERE i.accepted_at IS NULL
      ORDER BY i.created_at DESC`
  );
}

/**
 * The newest invitation still open for each address: not accepted and not
 * expired. Keyed by lower-case email, for the People tab's Re-invite button.
 */
export function openInvitesByEmail() {
  const rows = all(
    `SELECT email, MAX(created_at) AS sent_at, MAX(expires_at) AS expires_at
       FROM invites
      WHERE accepted_at IS NULL AND expires_at > ?
      GROUP BY email`,
    [nowIso()]
  );
  return new Map(rows.map((r) => [String(r.email).toLowerCase(), r]));
}

export function countAdmins() {
  return get("SELECT COUNT(*) AS n FROM users WHERE role = 'admin' AND status = 'active'").n;
}
