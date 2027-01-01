import 'dotenv/config';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

// Project root (the directory holding package.json), resolved from src/.
const rootDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const srcDir = path.join(rootDir, 'src');

const env = process.env.NODE_ENV || 'development';
const isProd = env === 'production';

/**
 * Everything the app writes lives here; see config.dataDir below.
 *
 * In production, with no DATA_DIR set, use the volume at /data when there is
 * one. fly.toml sets DATA_DIR, and scripts/start.sh falls back to /data too,
 * but a command run any other way -- `fly ssh console -C "npm run seed"`, say
 * -- may not see either, and would otherwise write to the container's own
 * disk: a database the site never reads, wiped on the next restart. Only in
 * production, so a developer's unrelated /data directory is never touched.
 */
const dataDir =
  process.env.DATA_DIR ||
  (isProd && fs.existsSync('/data') ? '/data' : path.join(rootDir, 'data'));

/**
 * Secrets must be supplied in production. In development we generate an
 * ephemeral one so `npm run dev` works on a fresh clone -- sessions simply
 * do not survive a restart, which is the safe failure mode.
 */
function secret(name) {
  const value = process.env[name];
  if (value && value.length >= 32) return value;
  if (isProd) {
    throw new Error(
      `${name} must be set to a random string of at least 32 characters in production. ` +
        'Generate one with:  node -e "console.log(require(\'crypto\').randomBytes(48).toString(\'base64url\'))"'
    );
  }
  if (value) {
    console.warn(`[config] ${name} is shorter than 32 chars; using an ephemeral dev secret instead.`);
  }
  return crypto.randomBytes(48).toString('base64url');
}

function bool(name, fallback) {
  const raw = process.env[name];
  if (raw == null || raw === '') return fallback;
  return ['1', 'true', 'yes', 'on'].includes(raw.toLowerCase());
}

function int(name, fallback) {
  const raw = Number.parseInt(process.env[name] ?? '', 10);
  return Number.isFinite(raw) ? raw : fallback;
}

/**
 * Outbound mail.
 *
 * Two transports. 'outbox' (the default) queues to the database and delivers
 * nothing, which is how the site bootstraps: an admin reads the first
 * invitation link straight out of the queue. 'smtp' delivers for real.
 *
 * Note for anyone reaching for IMAP credentials: IMAP reads a mailbox, it
 * cannot send. Sending is SMTP. Mail providers offer both, usually on the same
 * username and password, so the account is almost certainly the right one --
 * it is the host and port that differ.
 */
function mailConfig() {
  const transport = process.env.MAIL_TRANSPORT || 'outbox';
  if (!['outbox', 'smtp'].includes(transport)) {
    throw new Error(`MAIL_TRANSPORT must be 'outbox' or 'smtp', not '${transport}'.`);
  }

  const port = int('SMTP_PORT', 587);
  const smtp = {
    host: (process.env.SMTP_HOST || '').trim(),
    port,
    // 465 is implicit TLS from the first byte; 587 opens in the clear and
    // upgrades with STARTTLS. Getting this pair wrong is the single most
    // common cause of a connection that hangs and then times out.
    secure: bool('SMTP_SECURE', port === 465),
    user: process.env.SMTP_USER || '',
    pass: process.env.SMTP_PASS || '',
    requireTls: bool('SMTP_REQUIRE_TLS', true),
    // Escape hatch for an internal relay with a self-signed certificate.
    // Never for a public provider: it disables the check that the server you
    // are handing the password to is the one you meant.
    allowInvalidCerts: bool('SMTP_ALLOW_INVALID_CERTS', false),
  };

  // Fail loudly rather than fall back to queueing. Asking for smtp means
  // expecting mail to arrive, and silently not sending is the failure mode
  // this whole path exists to remove. Names only -- no values in the message.
  if (transport === 'smtp') {
    const missing = ['SMTP_HOST', 'SMTP_USER', 'SMTP_PASS'].filter((n) => !process.env[n]);
    if (missing.length) {
      throw new Error(
        `MAIL_TRANSPORT=smtp requires ${missing.join(', ')}. ` +
          'Set them in .env (chmod 600) or your secret manager, then check the ' +
          'connection with:  npm run mail:check -- you@example.com'
      );
    }
    if (smtp.allowInvalidCerts) {
      console.warn('[config] SMTP_ALLOW_INVALID_CERTS=1 — the mail server certificate is not being verified.');
    }
  }

  return {
    transport,
    from: process.env.MAIL_FROM || 'EAA Chapter 1699 <no-reply@eaa1699.org>',

    /**
     * Domains never to attempt delivery to.
     *
     * The defaults are the domains RFC 2606 reserves for documentation, which
     * is what the demo members and the test suites use. Nothing can receive
     * mail there, so an attempt only produces a bounce -- and enough bounces
     * against a new sending domain is how a chapter's mail starts going to
     * everyone's spam folder. The site is seeded with fictional members and its
     * tests generate real form submissions, so without this, switching on SMTP
     * in a development environment quietly damages the live domain's
     * reputation.
     */
    suppressDomains: new Set(
      (process.env.MAIL_SUPPRESS_DOMAINS ?? 'example.com,example.org,example.net,test,invalid,localhost')
        .split(',')
        .map((d) => d.trim().toLowerCase())
        .filter(Boolean)
    ),
    // Default replies to a mailbox somebody reads, since `from` is a no-reply.
    replyTo: (process.env.MAIL_REPLY_TO || '').trim(),
    // How often the background worker looks for due messages.
    pollSeconds: int('MAIL_POLL_SECONDS', 60),
    smtp,
  };
}

/**
 * Test mode: sample sign-ins (member, editor, admin, each board seat) listed on
 * the login page with one-click buttons. On by itself in a CoderFlow task
 * container (CODER_TASK_ID is set there), or with TEST_MODE=1 anywhere else;
 * TEST_MODE=0 turns it off. Forced off in production whatever the variables
 * say (the Docker image sets NODE_ENV=production), so a stray setting can
 * never put a known password on the live site.
 */
const inCoderFlow = Boolean(process.env.CODER_TASK_ID);
const testModeRequested = bool('TEST_MODE', inCoderFlow);
if (testModeRequested && isProd) {
  console.error('[config] TEST_MODE is set but NODE_ENV=production: test mode stays OFF. Remove TEST_MODE from this environment.');
}

export const config = {
  env,
  isProd,
  isDev: !isProd,
  testMode: testModeRequested && !isProd,

  // Fly-outs calendar: events found in feeds, imported lists and the API
  // further than this from 4B0 (statute miles, straight line) are left out.
  // Member-posted trips are not limited. 230 statute miles is about 200
  // nautical miles (Gary, Dec 18 2026; was 200). Read once at start-up.
  flyins: {
    radiusMiles: int('FLYIN_RADIUS_MILES', 230),
  },
  port: int('PORT', 3000),
  host: process.env.HOST || '0.0.0.0',

  // Behind a reverse proxy (nginx / Caddy / Fly / Render) set TRUST_PROXY=1 so
  // req.ip and `secure` cookies reflect the real client connection.
  trustProxy: int('TRUST_PROXY', 0),

  // Header the hosting proxy puts the visitor's address in, read in place of
  // req.ip when set. Fly: 'fly-client-ip' (set in fly.toml). Leave empty
  // anywhere clients can reach the app directly. See middleware/client-ip.js.
  clientIpHeader: (process.env.CLIENT_IP_HEADER || '').trim().toLowerCase(),

  /**
   * How to write `Location:` headers on redirects.
   *
   *   'prefix'   (default) prepend BASE_PATH. Correct when nothing in front
   *              rewrites redirects -- a plain nginx location block, or no
   *              proxy at all.
   *   'absolute' emit a fully-qualified URL built from BASE_URL + BASE_PATH.
   *              Use this behind proxies that rewrite Location headers.
   *              code-server's `/proxy/<port>/` prepends its own mount point,
   *              so a path we prefixed comes out prefixed twice and one we
   *              left bare comes out missing the outer hop. An absolute URL
   *              is passed through untouched, so it is right either way.
   *   'plain'    emit the path unchanged and let the proxy rewrite it.
   *
   * HTML links always carry BASE_PATH regardless: no proxy rewrites the body.
   */
  redirectMode: ['prefix', 'absolute', 'plain'].includes(process.env.REDIRECT_MODE || '')
    ? process.env.REDIRECT_MODE
    : 'prefix',

  /**
   * Path prefix the site is served under, e.g. "/chapter" when it lives at
   * example.org/chapter rather than at a domain root.
   *
   * Normally empty. It matters for development proxies (Coder, code-server,
   * Gitpod) that expose a port under a long path, and for shared hosting
   * where the chapter site is one app among several. Every generated URL is
   * prefixed with it, and incoming requests have it stripped, so the same
   * build works at a root or under a prefix.
   */
  basePath: (() => {
    const raw = (process.env.BASE_PATH || '').trim();
    if (!raw || raw === '/') return '';
    return `/${raw.replace(/^\/+|\/+$/g, '')}`;
  })(),

  rootDir,
  srcDir,
  viewsDir: path.join(srcDir, 'views'),
  publicDir: path.join(rootDir, 'public'),
  // The database and uploads live under dataDir by default, so pointing
  // DATA_DIR at a persistent volume moves everything stateful in one go.
  // DB_FILE and UPLOAD_DIR can still override individually.
  dataDir,
  uploadDir: process.env.UPLOAD_DIR || path.join(dataDir, 'uploads'),
  dbFile: process.env.DB_FILE || path.join(dataDir, 'eaa1699.sqlite'),

  secrets: {
    session: secret('SESSION_SECRET'),
    csrf: secret('CSRF_SECRET'),
    // Optional server-side "pepper" mixed into password hashes. Rotating it
    // invalidates every password, so it lives in config, never in the database.
    pepper: process.env.PASSWORD_PEPPER || '',
  },

  session: {
    cookieName: 'eaa1699.sid',
    maxAgeMs: int('SESSION_MAX_AGE_HOURS', 12) * 60 * 60 * 1000,
    secureCookies: bool('SECURE_COOKIES', isProd),
  },

  auth: {
    // Login throttling, enforced per account in addition to the per-IP limiter.
    maxFailedLogins: int('MAX_FAILED_LOGINS', 8),
    lockoutMinutes: int('LOCKOUT_MINUTES', 15),
    resetTokenTtlMinutes: int('RESET_TOKEN_TTL_MINUTES', 60),
    inviteTtlDays: int('INVITE_TTL_DAYS', 14),
    minPasswordLength: int('MIN_PASSWORD_LENGTH', 12),
  },

  uploads: {
    maxBytes: int('UPLOAD_MAX_BYTES', 12 * 1024 * 1024),
    maxFilesPerTool: int('UPLOAD_MAX_FILES', 8),
    // Gallery photos on one blog post (the cover image is separate).
    maxPostPhotos: int('POST_MAX_PHOTOS', 20),
    // Everything is re-encoded to these dimensions; originals are discarded.
    fullWidth: 1600,
    thumbWidth: 480,
  },

  // Chapter records (PDFs, Word, Excel...). Kept beside the database, outside
  // the web root, under random names.
  documents: {
    dir: process.env.DOCUMENT_DIR || path.join(dataDir, 'documents'),
    maxBytes: int('DOCUMENT_MAX_BYTES', 15 * 1024 * 1024),
  },

  // Automatic emails (meeting reminders, and later notices). Off in development so
  // a laptop does not email anybody; SCHEDULER=1 or 0 overrides. Officers can also
  // pause it from the Scheduled emails page without a deploy.
  scheduler: {
    enabled: process.env.SCHEDULER ? process.env.SCHEDULER !== '0' : isProd,
    reminderHour: int('REMINDER_HOUR', 9), // chapter time, on the day before
    newsletterHour: int('NEWSLETTER_HOUR', 21), // chapter time, on the last day of the month
  },

  mail: mailConfig(),

  /**
   * The nightly backup report: an email saying whether the backup is working,
   * proved by actually restoring it. See src/lib/backup-report.js.
   */
  // First-party visit counting (see src/lib/stats.js). STATS=0 turns it off.
  stats: {
    enabled: process.env.STATS !== '0',
  },

  backup: {
    // On in production, off in development, so a laptop or test container
    // does not email the chapter's admins a PROBLEM report every morning
    // about a backup it was never meant to have. BACKUP_REPORT=1 or 0
    // overrides either way. Only ever runs from server.js, never from tests or
    // scripts that merely import the app.
    reportEnabled: process.env.BACKUP_REPORT ? process.env.BACKUP_REPORT !== '0' : isProd,
    // Comma-separated. Empty means the oldest active administrator only: the
    // report is for whoever looks after the site, not the whole committee.
    reportTo: (process.env.BACKUP_REPORT_TO || '')
      .split(',')
      .map((s) => s.trim())
      .filter(Boolean),
    // What makes the scheduled check send mail: 'problem' (default: only when
    // the backup is failing), 'warning' (also for the "worth a look" items) or
    // 'always' (the old daily all-clear). Running the script by hand always sends.
    reportWhen: ['problem', 'warning', 'always'].includes(process.env.BACKUP_REPORT_WHEN)
      ? process.env.BACKUP_REPORT_WHEN
      : 'problem',
    // Hour of the day, chapter time (Eastern), at or after which it is sent.
    reportHour: Math.min(23, Math.max(0, int('BACKUP_REPORT_HOUR', 6))),
    // Set by scripts/start.sh when a Tigris bucket (or other replica) is
    // attached. Unset means the database is not being backed up at all.
    replicaUrl: process.env.LITESTREAM_REPLICA_URL || '',
    litestreamConfig: process.env.LITESTREAM_CONFIG || path.join(rootDir, 'litestream.yml'),
  },

  site: {
    name: 'EAA Chapter 1699',
    // The chapter's local time. Every date anyone types or reads on the site
    // is in this zone, whatever zone the server itself runs in (Fly: UTC).
    timeZone: 'America/New_York',
    tagline: 'Builders, pilots, and dreamers at South Albany Airport',
    chapterNumber: 1699,
    baseUrl: process.env.BASE_URL || `http://localhost:${int('PORT', 3000)}`,
    airport: {
      name: 'South Albany Airport',
      ident: '4B0',
      street: '6 Old School Road',
      city: 'Selkirk',
      state: 'NY',
      zip: '12158',
      latitude: 42.5632613,
      longitude: -73.8356388,
      // FAA data (AirNav, Oct 2026): one paved runway, low-intensity edge lights.
      runway: '01/19, 2,853 × 60 ft asphalt, lighted',
      ctaf: '122.9',
      fuel: '100LL and Jet A',
    },
    contactEmail: process.env.CONTACT_EMAIL || 'info@eaa1699.org',
    ein: '99-1529453',
  },

  /**
   * Email to the chapter's own address (info@), received by the mail provider
   * and posted to the site, where it lands in the contact inbox like a form
   * message. Off unless INBOUND_ADDRESSES and the provider secrets are set.
   * See src/lib/inbound.js and docs/custom-domain-guide.html.
   */
  inbound: {
    // The addresses we answer for, comma separated. Mail to any other address
    // at the domain (the provider accepts them all) is dropped.
    addresses: (process.env.INBOUND_ADDRESSES || '')
      .split(',')
      .map((a) => a.trim().toLowerCase())
      .filter(Boolean),
    // Resend: the webhook's signing secret, and an API key allowed to read
    // received email. Secrets: set with `fly secrets set`, never in fly.toml.
    webhookSecret: (process.env.RESEND_WEBHOOK_SECRET || '').trim(),
    apiKey: (process.env.RESEND_API_KEY || '').trim(),
    apiBase: (process.env.RESEND_API_BASE || 'https://api.resend.com').replace(/\/+$/, ''),
    // A sender who goes past either of these, by form or by email, is blocked
    // automatically (members are slowed down instead, never blocked).
    maxPerHour: int('INBOUND_MAX_PER_HOUR', 5),
    maxPerDay: int('INBOUND_MAX_PER_DAY', 10),
    // Longest message kept, in characters; the rest is cut with a note.
    maxChars: int('INBOUND_MAX_CHARS', 20000),
  },

  /**
   * Origins allowed to submit forms.
   *
   * The origin check compares the browser's `Origin` header against the host
   * the request arrived on. Behind a reverse proxy those differ: the browser
   * says `https://chapter.example.org`, the app sees `localhost:3000`. So the
   * public origin has to be declared, which BASE_URL already does. Extra
   * hostnames (a bare domain alongside a www one, say) go in ALLOWED_ORIGINS,
   * comma separated.
   */
  /**
   * Hostnames to keep closed behind an "opening soon" page
   * (src/middleware/hold.js). HOLD_UNTIL, an ISO time, lifts it by itself.
   */
  hold: {
    hosts: (process.env.HOLD_HOSTS || '')
      .split(',')
      .map((h) => h.trim().toLowerCase())
      .filter(Boolean),
    until: (() => {
      const raw = (process.env.HOLD_UNTIL || '').trim();
      if (!raw) return null;
      const d = new Date(raw);
      if (Number.isNaN(d.getTime())) {
        console.warn('[config] HOLD_UNTIL is not a date; the hold has no end time');
        return null;
      }
      return d;
    })(),
  },
  allowedOrigins: (() => {
    const raw = [process.env.BASE_URL, ...(process.env.ALLOWED_ORIGINS || '').split(',')];
    const out = new Set();
    for (const value of raw) {
      const trimmed = (value || '').trim();
      if (!trimmed) continue;
      try {
        out.add(new URL(trimmed).origin);
      } catch {
        console.warn(`[config] ignoring unparseable allowed origin: ${trimmed}`);
      }
    }
    return out;
  })(),
};

export default config;
