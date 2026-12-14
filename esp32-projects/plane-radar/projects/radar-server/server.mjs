#!/usr/bin/env node
/*
 * ESP32 Plane Radar · radar-server: the radar's history. Ticket 22 (GJA-1029).
 *
 *   node server.mjs                 port 8080, data in ./data/history.sqlite
 *   node server.mjs --demo          the pretend day made by demo.mjs (data/demo.sqlite)
 *   node server.mjs --port 9000     another port
 *
 * The radar PUSHES to it (outbound, so nothing ever connects in to the
 * radar): every 10 s, POST /api/ingest with its picture and the secret
 * token from token.txt (made on first start; put it on the radar's
 * settings page). Everything else is read-only (GET): the page at /
 * (Replay, Movements, Aircraft, Stats) and its /api/... data.
 *
 * Reach it from away from home over a VPN (Tailscale), never by opening a
 * port on your router. Needs Node 23.4 or newer (built-in SQLite). No
 * packages to install.
 */
import { createServer } from 'node:http';
import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import { randomBytes, timingSafeEqual } from 'node:crypto';
import { join, dirname } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import * as H from './db.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));

/* The shared secret. Made once, kept in token.txt (never in Git). */
export function loadToken(file = join(HERE, 'token.txt')) {
  if (process.env.RADAR_TOKEN) return process.env.RADAR_TOKEN.trim();
  if (!existsSync(file)) {
    writeFileSync(file, randomBytes(18).toString('base64url') + '\n', { mode: 0o600 });
    console.log(`A new token is in ${file}: copy it into the radar's settings page (History).`);
  }
  return readFileSync(file, 'utf8').trim();
}

const sameSecret = (a, b) => { const x = Buffer.from(a), y = Buffer.from(b); return x.length === y.length && timingSafeEqual(x, y); };

export function makeServer({ db, token, page = readFileSync(join(HERE, 'public', 'index.html')), log = console.log }) {
  let received = 0, refused = 0, lastFrom = '';
  const json = (res, code, body) => {
    res.writeHead(code, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' });
    res.end(JSON.stringify(body));
  };
  const n = (v, d) => (v === null || v === '' || !Number.isFinite(Number(v)) ? d : Number(v));
  return createServer((req, res) => {
    const url = new URL(req.url, 'http://x'), q = url.searchParams, path = url.pathname;
    try {
      if (req.method === 'POST' && path === '/api/ingest') {
        const auth = req.headers.authorization || '';
        if (!auth.startsWith('Bearer ') || !sameSecret(auth.slice(7).trim(), token)) {
          refused++; return json(res, 401, { error: 'wrong or missing token' });
        }
        let body = '', size = 0;
        req.on('data', c => { size += c.length; if (size > 256 * 1024) { req.destroy(); return; } body += c; });
        req.on('end', () => {
          let p;
          try { p = JSON.parse(body); } catch { return json(res, 400, { error: 'not JSON' }); }
          const v = H.validate(p);
          if (v.error) return json(res, 422, { error: v.error });
          const r = H.store(db, v);
          received++; lastFrom = req.socket.remoteAddress;
          if (received === 1 || received % 360 === 0) log(`Stored ${received} pictures (latest: ${v.site}, ${v.ac.length} aircraft) from ${lastFrom}`);
          json(res, 200, { ok: true, ...r });
        });
        return;
      }
      if (req.method !== 'GET') return json(res, 405, { error: 'read-only' });
      if (path === '/' || path === '/index.html') {
        res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
        return res.end(page);
      }
      const now = Date.now() / 1000;
      if (path === '/api/sites') return json(res, 200, H.sites(db));
      if (path === '/api/timeline') return json(res, 200, H.timeline(db, q.get('site') || '', n(q.get('from'), now - 86400), n(q.get('to'), now)));
      if (path === '/api/frame') return json(res, 200, H.frame(db, q.get('site') || '', n(q.get('t'), now)));
      if (path === '/api/track') return json(res, 200, H.track(db, q.get('hex') || '', n(q.get('from'), now - 3600), n(q.get('to'), now)));
      if (path === '/api/events') return json(res, 200, H.events(db, { field: q.get('field') || '', q: q.get('q') || '', from: n(q.get('from'), 0), to: n(q.get('to'), 4e9), limit: n(q.get('limit'), 200) }));
      if (path === '/api/aircraft') return json(res, 200, H.aircraft(db, q.get('q') || ''));
      if (path === '/api/stats') return json(res, 200, H.stats(db, q.get('field') || '', Math.min(Math.max(1, n(q.get('days'), 30)), 365), Math.trunc(n(q.get('off'), 0))));
      if (path === '/api/status') return json(res, 200, { received, refused, lastFrom, keep_days: H.KEEP_POSITIONS_DAYS });
      json(res, 404, { error: 'not found' });
    } catch (err) {
      log('Error: ' + err.message);
      json(res, 500, { error: 'server error' });
    }
  });
}

/* Run it (not when a test imports this file). */
if (import.meta.url === pathToFileURL(process.argv[1] || '').href) {
  const arg = (name, d) => { const i = process.argv.indexOf(name); return i > 0 && process.argv[i + 1] ? process.argv[i + 1] : d; };
  const demo = process.argv.includes('--demo');
  const db = H.openDb(process.env.RADAR_DB || join(HERE, 'data', demo ? 'demo.sqlite' : 'history.sqlite'));
  const token = loadToken();
  const port = Number(arg('--port', process.env.PORT || 8080));
  if (demo) console.log('Demo: showing the pretend day from demo.mjs (your real history is untouched).');
  setInterval(() => { const r = H.prune(db); if (r.snaps) console.log(`Pruned ${r.snaps} pictures over ${H.KEEP_POSITIONS_DAYS} days old`); }, 3600e3);
  H.prune(db);
  makeServer({ db, token }).listen(port, () => {
    console.log(`Radar history on http://localhost:${port}/  (the radar sends to http://<this computer's address>:${port}/api/ingest)`);
  });
}
