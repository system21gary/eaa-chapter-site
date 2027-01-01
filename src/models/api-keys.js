import crypto from 'node:crypto';
import { all, get, run, nowIso } from '../db/index.js';

/**
 * API keys, for programs that post to the site's API (src/routes/api.js).
 * A key looks like "eaa1699_" followed by 43 random characters. Only its
 * SHA-256 hash is stored, so a key cannot be read back: it is shown once, when
 * made, and a lost key is revoked and replaced.
 *
 * A key has one purpose (`scope`) and belongs to whoever made it. For the
 * newsletter that matters: what a key may do is what its owner may do at the
 * moment it is used, so the President's key stops approving the day somebody
 * else takes the seat (src/routes/api-newsletter.js).
 */
export const SCOPES = {
  'fly-ins': 'Add fly-ins to the calendar',
  newsletter: 'Work on the newsletter',
};

const PREFIX = 'eaa1699_';
const hash = (key) => crypto.createHash('sha256').update(String(key), 'utf8').digest('hex');

/** Makes a key. Returns { id, key }: the key itself is never available again. */
export function createKey(name, user, scope = 'fly-ins') {
  const key = PREFIX + crypto.randomBytes(32).toString('base64url');
  const info = run(
    'INSERT INTO api_keys (name, key_hash, key_prefix, created_by, created_at, scope) VALUES (?, ?, ?, ?, ?, ?)',
    [name, hash(key), key.slice(0, PREFIX.length + 6), user?.id ?? null, nowIso(), scope]
  );
  return { id: Number(info.lastInsertRowid), key };
}

/** The live key matching what a request presented, or null. Records the use. */
export function findByKey(presented) {
  const key = String(presented ?? '').trim();
  if (!key.startsWith(PREFIX) || key.length < PREFIX.length + 20 || key.length > 200) return null;
  // Looked up by hash: the presented key is never compared character by character.
  const row = get('SELECT id, name, scope, created_by, revoked_at FROM api_keys WHERE key_hash = ?', [hash(key)]);
  if (!row || row.revoked_at) return null;
  run('UPDATE api_keys SET last_used_at = ?, use_count = use_count + 1 WHERE id = ?', [nowIso(), row.id]);
  return { id: row.id, name: row.name, scope: row.scope, ownerId: row.created_by };
}

/** Every key, or one person's own. */
export function listKeys({ ownerId = null } = {}) {
  return all(
    `SELECT k.*, u.first_name AS creator_first, u.last_name AS creator_last,
            (SELECT COUNT(*) FROM flyin_events e WHERE e.api_key_id = k.id) AS flyin_count
       FROM api_keys k LEFT JOIN users u ON u.id = k.created_by
      WHERE ? IS NULL OR k.created_by = ?
      ORDER BY k.revoked_at IS NOT NULL, k.created_at DESC`,
    [ownerId, ownerId]
  );
}

export function getKey(id) {
  if (!Number.isInteger(Number(id))) return null;
  return get('SELECT * FROM api_keys WHERE id = ?', [Number(id)]) ?? null;
}

export function revokeKey(id) {
  run('UPDATE api_keys SET revoked_at = COALESCE(revoked_at, ?) WHERE id = ?', [nowIso(), Number(id)]);
}

/**
 * Deletes a revoked key for good; a live one has to be revoked first. Returns
 * whether it went. Fly-ins it added stay (their api_key_id becomes NULL), and the
 * activity log keeps the key's name.
 */
export function deleteRevokedKey(id) {
  return run('DELETE FROM api_keys WHERE id = ? AND revoked_at IS NOT NULL', [Number(id)]).changes > 0;
}
