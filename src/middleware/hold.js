import config from '../config.js';

/**
 * Keeps named hostnames closed for a while: every request for one of them gets
 * a short "opening soon" page (503, not cached, not indexed) instead of the
 * site, while the fly.dev address carries on as normal.
 *
 * Added 22 Dec 2026: eaa1699.org already points at Fly, but the chapter must
 * not use it until 1 January 2027. Holding it here leaves DNS and the
 * certificates alone, so opening is a matter of time (HOLD_UNTIL) or of
 * removing HOLD_HOSTS, not of another round of GoDaddy changes.
 *
 *   HOLD_HOSTS   comma-separated hostnames, e.g. eaa1699.org,www.eaa1699.org
 *   HOLD_UNTIL   optional ISO time the hold lifts by itself; without it the
 *                hold lasts until HOLD_HOSTS is removed
 */
function active(now = Date.now()) {
  const { hosts, until } = config.hold;
  if (!hosts.length) return false;
  return !until || now < until.getTime();
}

function openingText() {
  const { until } = config.hold;
  if (!until) return 'Our new website is coming soon.';
  const day = until.toLocaleDateString('en-US', {
    timeZone: config.site.timeZone || 'America/New_York',
    month: 'long',
    day: 'numeric',
    year: 'numeric',
  });
  return `Our new website opens on ${day}.`;
}

const escape = (s) => String(s).replace(/[&<>"']/g, (c) => `&#${c.charCodeAt(0)};`);

export function holdHosts(req, res, next) {
  if (!active()) return next();
  // Both the Host header and Express's view of it (which may come from
  // X-Forwarded-Host behind a trusted proxy): held if either names a held host.
  const clean = (h) => String(h || '').toLowerCase().replace(/:\d+$/, '').replace(/\.$/, '');
  const named = [clean(req.get('host')), clean(req.hostname)];
  if (!named.some((h) => config.hold.hosts.includes(h)) || req.path === '/healthz') return next();

  const until = config.hold.until;
  const wait = until ? Math.max(60, Math.ceil((until.getTime() - Date.now()) / 1000)) : 3600;
  res.set({
    'Cache-Control': 'no-store',
    'Retry-After': String(Math.min(wait, 7 * 86400)),
    'X-Robots-Tag': 'noindex, nofollow',
  });
  const name = escape(config.site.name || 'EAA Chapter 1699');
  res.status(503).type('html').send(`<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="robots" content="noindex, nofollow">
<title>${name}</title>
<style>
  html,body{height:100%;margin:0}
  body{display:grid;place-items:center;background:#0f2a44;color:#f5f1e8;
       font-family:system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;text-align:center;padding:1.5rem;box-sizing:border-box}
  .card{max-width:32rem}
  .mark{font-size:2.6rem;line-height:1;margin-bottom:1rem}
  h1{font-size:clamp(1.6rem,4vw,2.2rem);margin:0 0 .6rem;letter-spacing:.01em}
  p{margin:0;font-size:1.1rem;color:#d8d2c4}
  .rule{width:3rem;height:3px;background:#e8a33d;border-radius:2px;margin:1.2rem auto}
</style></head>
<body><main class="card">
  <div class="mark" aria-hidden="true">&#9992;</div>
  <h1>${name}</h1>
  <div class="rule"></div>
  <p>${escape(openingText())}</p>
</main></body></html>`);
}
