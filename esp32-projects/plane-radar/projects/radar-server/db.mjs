/*
 * ESP32 Plane Radar · radar-server/db.mjs: the history, in one SQLite file.
 * Ticket 22 (GJA-1029).
 *
 * Node's own SQLite (node:sqlite, Node 23.4 or newer): nothing to install.
 *
 *   snaps   one row per picture the radar sent (every 10 s): when, where
 *   pos     the aircraft in each picture (kept 90 days): where, how high, how fast
 *   idents  who they were: hex, callsign, registration, type, airline, route.
 *           Stored once and pointed to, not repeated 8,640 times a day:
 *           that halves the file (a day of 30 aircraft: about 15 MB)
 *   events  arrivals and departures (kept forever; the same one only once)
 *   sites   each airport a radar has looked at, with its runway diagram
 *
 * Honest by design: a picture is stored as the radar saw it. A gap in the
 * pictures stays a gap (the replay says "no data"), never filled in. "~"
 * (inferred) and "Likely" come from the radar and are kept as they were.
 */
import { DatabaseSync } from 'node:sqlite';
import { mkdirSync } from 'node:fs';
import { dirname } from 'node:path';

export const KEEP_POSITIONS_DAYS = 90;
export const GAP_S = 30;               /* no picture for 30 s: a gap */
export const DR_MAX_S = 15;            /* the radar's dead-reckoning limit */

export function openDb(file) {
  if (file !== ':memory:') mkdirSync(dirname(file), { recursive: true });
  const db = new DatabaseSync(file);
  db.exec(`
    PRAGMA journal_mode = WAL;
    PRAGMA synchronous = NORMAL;
    PRAGMA busy_timeout = 5000;
    CREATE TABLE IF NOT EXISTS sites (code TEXT PRIMARY KEY, name TEXT, lat REAL, lon REAL, rwy TEXT,
                                      first INTEGER, last INTEGER, version TEXT);
    CREATE TABLE IF NOT EXISTS snaps (id INTEGER PRIMARY KEY, site TEXT NOT NULL, t INTEGER NOT NULL,
                                      fix REAL NOT NULL, range INTEGER, n INTEGER);
    CREATE INDEX IF NOT EXISTS snaps_site_t ON snaps (site, t);
    CREATE INDEX IF NOT EXISTS snaps_t ON snaps (t);
    CREATE TABLE IF NOT EXISTS idents (id INTEGER PRIMARY KEY, hex TEXT NOT NULL, cs TEXT, reg TEXT, type TEXT,
                                       descr TEXT, airline TEXT, sq TEXT, rfrom TEXT, rto TEXT, rfit INTEGER, src INTEGER, cat INTEGER,
                                       UNIQUE (hex, cs, reg, type, descr, airline, sq, rfrom, rto, rfit, src, cat));
    CREATE INDEX IF NOT EXISTS idents_hex ON idents (hex);
    CREATE INDEX IF NOT EXISTS idents_cs ON idents (cs);
    CREATE INDEX IF NOT EXISTS idents_reg ON idents (reg);
    CREATE TABLE IF NOT EXISTS pos (snap INTEGER NOT NULL, ident INTEGER NOT NULL, lat REAL, lon REAL, alt INTEGER,
                                    gnd INTEGER, gs INTEGER, trk INTEGER, vs INTEGER, age REAL);
    CREATE INDEX IF NOT EXISTS pos_snap ON pos (snap);
    CREATE INDEX IF NOT EXISTS pos_ident ON pos (ident, snap);
    CREATE TABLE IF NOT EXISTS events (id INTEGER PRIMARY KEY, field TEXT NOT NULL, t INTEGER NOT NULL,
                                       arr INTEGER NOT NULL, inf INTEGER NOT NULL, cs TEXT NOT NULL,
                                       tail TEXT, type TEXT, other TEXT, UNIQUE (field, t, cs, arr));
    CREATE INDEX IF NOT EXISTS events_t ON events (t);
  `);
  return db;
}

const str = (v, max) => (typeof v === 'string' ? v.slice(0, max) : '');
const num = (v, lo, hi, d = null) => (typeof v === 'number' && Number.isFinite(v) && v >= lo && v <= hi ? v : d);

/* Check one picture from the radar (the mirror's JSON, ticket 21). Returns
 * a clean copy, or a reason it can't be used. Never trust what arrives. */
export function validate(p) {
  if (!p || typeof p !== 'object' || p.v !== 1) return { error: 'not a radar picture (v must be 1)' };
  const now = num(p.now, 1.7e9, 4e9);
  if (now === null) return { error: "the radar's clock isn't set yet (now)" };
  const c = p.centre;
  if (!c || typeof c !== 'object' || !/^[A-Z0-9]{3,4}$/.test(c.code ?? '')) return { error: 'centre.code missing' };
  const clat = num(c.lat, -90, 90), clon = num(c.lon, -180, 180);
  if (clat === null || clon === null) return { error: 'centre position missing' };
  const fixAge = num(p.fix_age, -1, 600000, -1);
  if (fixAge < 0) return { error: 'demo traffic: not stored' };
  const ac = Array.isArray(p.ac) ? p.ac.slice(0, 300) : [];
  const out = [];
  for (const a of ac) {
    if (!a || typeof a !== 'object' || a.blk) continue;                 /* privacy: never stored */
    const lat = num(a.lat, -90, 90), lon = num(a.lon, -180, 180), hex = str(a.hex, 7);
    if (lat === null || lon === null || !/^[0-9a-f~]{1,7}$/i.test(hex)) continue;
    out.push({ hex: hex.toLowerCase(), cs: str(a.cs, 8), reg: str(a.reg, 10), type: str(a.type, 4), descr: str(a.desc, 33),
      airline: str(a.airline, 31), lat, lon, alt: Math.trunc(num(a.alt, -2000, 70000, 0)), gnd: a.gnd ? 1 : 0,
      gs: Math.trunc(num(a.gs, 0, 2000, 0)), trk: Math.trunc(num(a.trk, 0, 359, 0)), vs: Math.trunc(num(a.vs, -20000, 20000, 0)),
      age: num(a.age, 0, 600, 0), src: a.src === 1 ? 1 : 0, cat: Math.trunc(num(a.cat, 0, 15, 0)), sq: str(a.sq, 4),
      rfrom: a.rfit ? str(a.from, 4) : '', rto: a.rfit ? str(a.to, 4) : '', rfit: a.rfit ? 1 : 0 });
  }
  const log = [];
  for (const e of Array.isArray(p.log) ? p.log.slice(0, 50) : []) {
    const t = num(e?.t, 1.7e9, 4e9), cs = str(e?.cs, 8), field = str(e?.field, 4);
    if (t === null || !cs || !/^[A-Z0-9]{3,4}$/.test(field)) continue;
    log.push({ t, arr: e.arr ? 1 : 0, inf: e.inf ? 1 : 0, cs, tail: str(e.tail, 9), type: str(e.type, 33), other: str(e.other, 4), field });
  }
  const rwy = Array.isArray(c.rwy) ? c.rwy.slice(0, 16).filter(r => Array.isArray(r) && r.length === 4 && r.every(x => Number.isInteger(x) && x >= -128 && x <= 127)) : [];
  return { site: c.code, name: str(c.name, 40), clat, clon, rwy, now, fix: now - fixAge / 1000, range: Math.trunc(num(p.range, 1, 250, 25)),
           version: str(p.version, 31), ac: out, log };
}

/* Store one checked picture. Events: INSERT OR IGNORE, so the same event,
 * sent in many pictures (the radar's log holds 8), is kept once. */
export function store(db, v) {
  db.exec('BEGIN');
  try {
    db.prepare(`INSERT INTO sites (code, name, lat, lon, rwy, first, last, version) VALUES (?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT (code) DO UPDATE SET name = excluded.name, lat = excluded.lat, lon = excluded.lon,
                rwy = excluded.rwy, last = excluded.last, version = excluded.version`)
      .run(v.site, v.name, v.clat, v.clon, JSON.stringify(v.rwy), v.now, v.now, v.version);
    const snap = db.prepare('INSERT INTO snaps (site, t, fix, range, n) VALUES (?, ?, ?, ?, ?)')
      .run(v.site, v.now, v.fix, v.range, v.ac.length).lastInsertRowid;
    const ident = db.prepare(`INSERT INTO idents (hex, cs, reg, type, descr, airline, sq, rfrom, rto, rfit, src, cat)
                              VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT DO UPDATE SET hex = hex RETURNING id`);
    const ins = db.prepare('INSERT INTO pos (snap, ident, lat, lon, alt, gnd, gs, trk, vs, age) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)');
    for (const a of v.ac) {
      const id = ident.get(a.hex, a.cs, a.reg, a.type, a.descr, a.airline, a.sq, a.rfrom, a.rto, a.rfit, a.src, a.cat).id;
      ins.run(snap, id, a.lat, a.lon, a.alt, a.gnd, a.gs, a.trk, a.vs, a.age);
    }
    const ev = db.prepare('INSERT OR IGNORE INTO events (field, t, arr, inf, cs, tail, type, other) VALUES (?, ?, ?, ?, ?, ?, ?, ?)');
    let added = 0;
    for (const e of v.log) added += Number(ev.run(e.field, e.t, e.arr, e.inf, e.cs, e.tail, e.type, e.other).changes);
    db.exec('COMMIT');
    return { snap: Number(snap), aircraft: v.ac.length, events_new: added };
  } catch (err) { db.exec('ROLLBACK'); throw err; }
}

/* Positions older than 90 days go (events stay forever). */
export function prune(db, now = Date.now() / 1000) {
  const cutoff = now - KEEP_POSITIONS_DAYS * 86400;
  db.exec('BEGIN');
  const p = db.prepare('DELETE FROM pos WHERE snap IN (SELECT id FROM snaps WHERE t < ?)').run(cutoff).changes;
  const s = db.prepare('DELETE FROM snaps WHERE t < ?').run(cutoff).changes;
  if (s) db.exec('DELETE FROM idents WHERE id NOT IN (SELECT DISTINCT ident FROM pos)');   /* nobody points to them now */
  db.exec('COMMIT');
  return { snaps: Number(s), positions: Number(p) };
}

export const sites = db => db.prepare(`SELECT s.code, s.name, s.lat, s.lon, s.last, s.version,
  (SELECT MIN(t) FROM snaps WHERE site = s.code) AS first_snap FROM sites s ORDER BY s.last DESC`).all();

/* The pictures in a time window: [t, aircraft] each, for the slider's coverage bar. */
export const timeline = (db, site, from, to) =>
  db.prepare('SELECT t, n FROM snaps WHERE site = ? AND t >= ? AND t <= ? ORDER BY t').all(site, from, to).map(r => [r.t, r.n]);

/* The radar at time t: the last picture at or before t, if it's no more than
 * GAP_S old; else a gap. Shaped like the mirror's JSON (fix_age, age), so a
 * page can move each aircraft on exactly as the radar did (dead reckoning). */
export function frame(db, site, t) {
  const s = db.prepare('SELECT * FROM snaps WHERE site = ? AND t <= ? ORDER BY t DESC LIMIT 1').get(site, t);
  const st = db.prepare('SELECT * FROM sites WHERE code = ?').get(site);
  if (!st) return { error: 'no such site' };
  const centre = { code: st.code, name: st.name, lat: st.lat, lon: st.lon, rwy: JSON.parse(st.rwy || '[]') };
  if (!s || t - s.t > GAP_S) {
    const next = db.prepare('SELECT t FROM snaps WHERE site = ? AND t > ? ORDER BY t LIMIT 1').get(site, t);
    return { gap: true, t, centre, last: s ? s.t : null, next: next ? next.t : null };
  }
  const ac = db.prepare('SELECT * FROM pos p JOIN idents i ON i.id = p.ident WHERE p.snap = ?').all(s.id).map(a => ({ hex: a.hex, cs: a.cs, reg: a.reg, type: a.type,
    desc: a.descr, airline: a.airline, lat: a.lat, lon: a.lon, alt: a.alt, gnd: !!a.gnd, gs: a.gs, trk: a.trk, vs: a.vs,
    age: a.age, src: a.src, cat: a.cat, sq: a.sq, from: a.rfrom, to: a.rto, rfit: !!a.rfit, blk: false }));
  return { t, snap_t: s.t, fix_age: Math.round((t - s.fix) * 1000), range: s.range, centre, ac };
}

/* One aircraft's track over a window: where it was in each picture. */
export const track = (db, hex, from, to) =>
  db.prepare(`SELECT s.t - p.age AS t, p.lat, p.lon, p.alt, p.gnd FROM pos p JOIN snaps s ON s.id = p.snap JOIN idents i ON i.id = p.ident
              WHERE i.hex = ? AND s.t >= ? AND s.t <= ? ORDER BY s.t`).all(hex.toLowerCase(), from, to);

/* The movements archive: search callsign, tail, type or the other airport. */
export function events(db, { field = '', q = '', from = 0, to = 4e9, limit = 200 } = {}) {
  const like = `%${String(q).toUpperCase().replace(/[%_\\]/g, c => '\\' + c)}%`;
  return db.prepare(`SELECT field, t, arr, inf, cs, tail, type, other FROM events
                     WHERE (? = '' OR field = ?) AND t >= ? AND t <= ?
                       AND (? = '%%' OR UPPER(cs) LIKE ? ESCAPE '\\' OR UPPER(tail) LIKE ? ESCAPE '\\'
                            OR UPPER(type) LIKE ? ESCAPE '\\' OR UPPER(other) LIKE ? ESCAPE '\\')
                     ORDER BY t DESC LIMIT ?`)
    .all(field, field, from, to, like, like, like, like, like, Math.min(Math.max(1, limit | 0), 1000))
    .map(e => ({ ...e, arr: !!e.arr, inf: !!e.inf }));
}

/* One aircraft: everything it was called, when it was seen, its movements. */
export function aircraft(db, query) {
  const q = String(query).trim();
  let hexes = db.prepare('SELECT DISTINCT hex FROM idents WHERE hex = ? OR UPPER(cs) = ? OR UPPER(reg) = ? LIMIT 20')
    .all(q.toLowerCase(), q.toUpperCase(), q.toUpperCase()).map(r => r.hex);
  if (!hexes.length && q) {                    /* only in the Movements log: still show its movements */
    const ev = db.prepare('SELECT field, t, arr, inf, cs, tail, type, other FROM events WHERE UPPER(cs) = ? OR UPPER(tail) = ? ORDER BY t DESC LIMIT 200')
      .all(q.toUpperCase(), q.toUpperCase()).map(e => ({ ...e, arr: !!e.arr, inf: !!e.inf }));
    if (ev.length) return [{ hex: null, callsigns: [...new Set(ev.map(e => e.cs))], regs: [...new Set(ev.map(e => e.tail).filter(Boolean))],
                             types: [...new Set(ev.map(e => e.type).filter(Boolean))], airlines: [], first: null, last: null, pictures: 0, days: [], events: ev }];
  }
  return hexes.map(hex => {
    const names = db.prepare('SELECT DISTINCT cs, reg, type, descr, airline FROM idents WHERE hex = ? LIMIT 50').all(hex);
    const span = db.prepare(`SELECT MIN(s.t) AS first, MAX(s.t) AS last, COUNT(*) AS pictures FROM pos p JOIN snaps s ON s.id = p.snap
                             WHERE p.ident IN (SELECT id FROM idents WHERE hex = ?)`).get(hex);
    const days = db.prepare(`SELECT date(s.t, 'unixepoch') AS day, s.site, MIN(s.t) AS first, MAX(s.t) AS last, COUNT(*) AS pictures
                             FROM pos p JOIN snaps s ON s.id = p.snap WHERE p.ident IN (SELECT id FROM idents WHERE hex = ?)
                             GROUP BY day, s.site ORDER BY day DESC LIMIT 120`).all(hex);
    const css = [...new Set(names.map(n => n.cs).filter(Boolean))], regs = [...new Set(names.map(n => n.reg).filter(Boolean))];
    const ev = css.length ? db.prepare(`SELECT field, t, arr, inf, cs, tail, type, other FROM events WHERE cs IN (${css.map(() => '?').join(',')})
                                        ${regs.length ? `OR tail IN (${regs.map(() => '?').join(',')})` : ''} ORDER BY t DESC LIMIT 200`).all(...css, ...regs)
      .map(e => ({ ...e, arr: !!e.arr, inf: !!e.inf })) : [];
    return { hex, callsigns: css, regs, types: [...new Set(names.map(n => n.descr || n.type).filter(Boolean))],
             airlines: [...new Set(names.map(n => n.airline).filter(Boolean))], ...span, days, events: ev };
  });
}

/* Stats for a field over the last 'days' days, in the viewer's time zone
 * ('offMin': local = UTC + offMin minutes): per day, per hour, airlines. */
export function stats(db, field, days, offMin, now = Date.now() / 1000) {
  const from = now - days * 86400, off = `${offMin >= 0 ? '+' : ''}${offMin} minutes`;
  const perDay = db.prepare(`SELECT date(t, 'unixepoch', ?) AS day, SUM(arr) AS arr, SUM(1 - arr) AS dep, SUM(inf) AS inferred
                             FROM events WHERE field = ? AND t >= ? GROUP BY day ORDER BY day`).all(off, field, from);
  const perHour = db.prepare(`SELECT CAST(strftime('%H', t, 'unixepoch', ?) AS INTEGER) AS hour, SUM(arr) AS arr, SUM(1 - arr) AS dep
                              FROM events WHERE field = ? AND t >= ? GROUP BY hour ORDER BY hour`).all(off, field, from);
  const airlines = db.prepare(`SELECT substr(cs, 1, 3) AS code, COUNT(*) AS n FROM events
                               WHERE field = ? AND t >= ? AND cs GLOB '[A-Z][A-Z][A-Z][0-9]*' GROUP BY code ORDER BY n DESC LIMIT 10`).all(field, from);
  const names = db.prepare("SELECT substr(cs, 1, 3) AS code, MAX(airline) AS name FROM idents WHERE airline != '' AND cs GLOB '[A-Z][A-Z][A-Z][0-9]*' GROUP BY code").all();
  const nameOf = Object.fromEntries(names.map(r => [r.code, r.name]));
  /* How much of each day the radar was sending: no pictures = no data (not zero movements). */
  const coverage = db.prepare(`SELECT date(t, 'unixepoch', ?) AS day, COUNT(*) AS pictures FROM snaps WHERE site = ? AND t >= ? GROUP BY day`).all(off, field, from);
  const total = perDay.reduce((s, d) => ({ arr: s.arr + d.arr, dep: s.dep + d.dep, inferred: s.inferred + d.inferred }), { arr: 0, dep: 0, inferred: 0 });
  return { field, days, total, perDay, perHour, coverage, airlines: airlines.map(a => ({ ...a, name: nameOf[a.code] || '' })) };
}
