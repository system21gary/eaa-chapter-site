import config from '../config.js';
import { all, get, run, nowIso } from '../db/index.js';
import * as Users from '../models/users.js';
import { hashPassword } from './passwords.js';

/**
 * Test mode (TEST_MODE=1, never in production; see config.js).
 *
 * Makes sure there is a sample account for every kind of person, all sharing
 * one published password, so the Members Corner can be tried as each of them.
 * The login page lists them, with a one-click sign-in.
 *
 * Board offices have one holder each. A test account takes an office only when
 * it is vacant; when somebody already holds it (seed data, or a copy of real
 * data), the panel offers that person instead, so nobody is moved out of an
 * office by turning test mode on.
 *
 * When test mode is off, every test account's password is cleared at startup,
 * so the published password stops working the moment the flag goes.
 */

export const TEST_PASSWORD = 'test-mode-hangar-1699';

/** Domain reserved for documentation (RFC 2606): mail to it is never attempted. */
export const TEST_ACCOUNTS = [
  { key: 'member', email: 'test.member@example.com', first: 'Mia', last: 'Member (test)', role: 'member', office: null, label: 'Regular member', what: 'Blog, Tool Locker, builds, directory, documents, fly-outs' },
  { key: 'editor', email: 'test.editor@example.com', first: 'Eddie', last: 'Editor (test)', role: 'editor', office: null, label: 'Editor', what: 'Also writes blog posts, runs events and the inbox, manages fly-in feeds' },
  { key: 'admin', email: 'test.admin@example.com', first: 'Ada', last: 'Admin (test)', role: 'admin', office: null, label: 'Administrator', what: 'Also people, requests, member import, stats and the log' },
  { key: 'president', email: 'test.president@example.com', first: 'Pat', last: 'President (test)', role: 'member', office: 'president', label: 'President', what: 'Board: approves documents and notices, publishes' },
  { key: 'vice_president', email: 'test.vp@example.com', first: 'Val', last: 'Vice (test)', role: 'member', office: 'vice_president', label: 'Vice President', what: 'Board: approves documents and notices, publishes' },
  { key: 'secretary', email: 'test.secretary@example.com', first: 'Sam', last: 'Secretary (test)', role: 'member', office: 'secretary', label: 'Secretary', what: 'Board: minutes, approves notices, publishes' },
  { key: 'treasurer', email: 'test.treasurer@example.com', first: 'Terry', last: 'Treasurer (test)', role: 'member', office: 'treasurer', label: 'Treasurer', what: 'Board: adds and submits documents' },
  { key: 'board_member', email: 'test.board@example.com', first: 'Bo', last: 'Board (test)', role: 'member', office: 'board_member', label: 'Board member', what: 'Board: board workspace and board-only documents' },
];

const EMAILS = TEST_ACCOUNTS.map((a) => a.email);

/** Creates or repairs the test accounts. Called at startup when test mode is on. */
export async function ensureTestAccounts() {
  const hash = await hashPassword(TEST_PASSWORD);
  const ts = nowIso();
  for (const a of TEST_ACCOUNTS) {
    let user = Users.findByEmail(a.email);
    if (!user) user = Users.createUser({ email: a.email, firstName: a.first, lastName: a.last, role: a.role, status: 'active' });
    run(
      `UPDATE users SET role = ?, status = 'active', password_hash = ?, password_set_at = COALESCE(password_set_at, ?),
              failed_logins = 0, locked_until = NULL, updated_at = ? WHERE id = ?`,
      [a.role, hash, ts, ts, user.id]
    );
    if (a.office && user.board_role !== a.office) {
      const holder = Users.isSharedSeat(a.office) ? null : get('SELECT id FROM users WHERE board_role = ? AND id != ?', [a.office, user.id]);
      if (!holder) Users.setBoardRole(user.id, a.office);
    }
  }
}

/** Takes the published password off the test accounts. Called at startup when test mode is off. */
export function disableTestAccounts() {
  const marks = EMAILS.map(() => '?').join(',');
  const info = run(`UPDATE users SET password_hash = NULL WHERE email IN (${marks}) AND password_hash IS NOT NULL`, EMAILS);
  return Number(info.changes);
}

/**
 * Who the login page offers: each test account, and for each office held by
 * somebody else, that person. Each entry: { key, label, what, user, isTest }.
 */
export function sampleLogins() {
  const byEmail = new Map(
    all(`SELECT id, email, first_name, last_name, display_name, role, status, board_role FROM users WHERE email IN (${EMAILS.map(() => '?').join(',')})`, EMAILS)
      .map((u) => [u.email, u])
  );
  const out = [];
  for (const a of TEST_ACCOUNTS) {
    let user = byEmail.get(a.email);
    let isTest = true;
    if (a.office && !Users.isSharedSeat(a.office) && user?.board_role !== a.office) {
      const holder = get("SELECT id, email, first_name, last_name, display_name, role, status, board_role FROM users WHERE board_role = ? AND status = 'active'", [a.office]);
      if (holder) {
        user = holder;
        isTest = false;
      }
    }
    if (user) out.push({ key: a.key, label: a.label, what: a.what, user, isTest });
  }
  return out;
}

/** The account behind a key on the panel, or null. Only these can be signed in as. */
export function userForKey(key) {
  return sampleLogins().find((s) => s.key === key)?.user ?? null;
}

export const enabled = () => config.testMode;
