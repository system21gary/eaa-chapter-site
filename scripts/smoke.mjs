/**
 * End-to-end smoke test.
 *
 * Drives the site the way a browser would -- cookies, CSRF tokens, redirects --
 * through the real password-reset flow, then walks every members-only page.
 * Run against a *development* server:  node scripts/smoke.mjs
 */
import * as Users from '../src/models/users.js';
import { all, get, run } from '../src/db/index.js';
import fs from 'node:fs';
import crypto from 'node:crypto';
import { documentPath } from '../src/lib/document-files.js';
import * as Scheduler from '../src/lib/scheduler.js';
import * as Notices from '../src/lib/notices.js';
import * as Minutes from '../src/lib/minutes.js';
import * as Newsletter from '../src/lib/newsletter.js';
import * as Posts from '../src/models/posts.js';
import { SITE_UPDATES } from '../src/content/site-updates.js';
import { todosFor } from '../src/lib/todos.js';
import * as Mail from '../src/lib/mailer.js';
import { eventReminderEmail, meetingNoticeEmail, eventUpdateEmail, newsletterEmail, contactNotificationEmail, contactReplyEmail, inlineAttachments } from '../src/lib/mailer.js';
import { formatReport } from '../src/lib/backup-report.js';
import nodemailer from 'nodemailer';
import { makeToken } from '../src/lib/unsubscribe.js';
import { zonedToUtc } from '../src/lib/localtime.js';
import config from '../src/config.js';
import { parseLocal, toLocalInput, toLocalDateInput } from '../src/lib/localtime.js';
import zlib from 'node:zlib';
import * as Flyins from '../src/models/flyins.js';
import * as ApiKeys from '../src/models/api-keys.js';
import { checkList } from '../src/lib/flyin-import.js';
import * as Events from '../src/models/events.js';
import { parseTime } from '../public/js/time-text.mjs';
import * as FlyinFeeds from '../src/lib/flyin-feeds.js';
import { signForTest } from '../src/lib/inbound.js';
import http from 'node:http';

/**
 * This suite submits the contact form, requests an account, and triggers a
 * password reset -- all of which generate real mail once a transport is live.
 * Run against a server configured for SMTP and it emails actual people,
 * including whoever CONTACT_EMAIL points at, every time.
 *
 * So: refuse by default, and make saying otherwise deliberate.
 *
 * This reads the .env this script shares with the server, which is how the pair
 * is actually run. It cannot see the configuration of a *remote* server -- so
 * this is a seatbelt against the common mistake, not a guarantee. Delivery is
 * the server's job, and only restarting the server with MAIL_TRANSPORT=outbox
 * genuinely stops it; overriding the variable here only silences this check.
 */
if (config.mail.transport === 'smtp' && !process.argv.includes('--allow-live-mail')) {
  console.error(
    '\nRefusing to run: MAIL_TRANSPORT=smtp in .env, so this suite would send real\n' +
      'email to real addresses (a password reset to the admin, form notifications\n' +
      'to CONTACT_EMAIL) on every run.\n\n' +
      'To test without sending, restart the *server* with mail off:\n\n' +
      '  MAIL_TRANSPORT=outbox node server.js\n\n' +
      'Or pass --allow-live-mail if you do want the mail to go out.\n'
  );
  process.exit(1);
}

const BASE = process.env.BASE_URL || 'http://localhost:3000';
/**
 * The suite's own administrator, not the chapter's.
 *
 * This used to sign in as the real admin, which meant every run reset that
 * person's password and -- because issuing a reset token invalidates any
 * outstanding one -- silently killed a reset link they might be part-way
 * through using. Running the tests should not be able to lock an officer out of
 * their own site.
 *
 * The address is on a reserved documentation domain, so mail to it is never
 * attempted. The account is created on demand and removed again in Cleanup.
 */
const EMAIL = process.env.SMOKE_EMAIL || 'smoke.test.admin@example.com';
const PASSWORD = 'correct-horse-battery-hangar-42';

function ensureTestAdmin() {
  // A membership application for this address should be impossible -- the /join
  // route drops requests from people who already have accounts. But an
  // interrupted run can leave one behind, and because at most one application
  // per address may be open, that stale row then makes a later run's check look
  // like a failure in the route rather than leftover state. Clear it first.
  run('DELETE FROM membership_applications WHERE email = ?', [EMAIL]);

  let user = Users.findByEmail(EMAIL);
  if (!user) {
    Users.createUser({
      email: EMAIL,
      firstName: 'Smoke',
      lastName: 'Test',
      role: 'admin',
      status: 'active',
    });
    user = Users.findByEmail(EMAIL);
  } else if (user.role !== 'admin' || user.status !== 'active') {
    // Left over from an interrupted run in a state that cannot sign in.
    Users.setRole(user.id, 'admin');
    run("UPDATE users SET status = 'active' WHERE id = ?", [user.id]);
    user = Users.findByEmail(EMAIL);
  }
  return user;
}

let cookie = '';
let pass = 0;
let fail = 0;

function record(ok, label, extra = '') {
  if (ok) {
    pass += 1;
    console.log(`  ok   ${label}`);
  } else {
    fail += 1;
    console.log(`  FAIL ${label} ${extra}`);
  }
}

async function req(path, { method = 'GET', body = null, expect = null, redirect = 'manual', origin = null } = {}) {
  const headers = { cookie };
  let payload;
  if (body) {
    headers['content-type'] = 'application/x-www-form-urlencoded';
    payload = new URLSearchParams(body).toString();
    headers.origin = origin ?? BASE;
  }
  const res = await fetch(`${BASE}${path}`, { method, headers, body: payload, redirect });

  const setCookie = res.headers.getSetCookie?.() ?? [];
  for (const c of setCookie) {
    const pair = c.split(';')[0];
    if (pair.startsWith('eaa1699.sid=')) cookie = pair;
  }

  const text = res.headers.get('content-type')?.includes('text') ? await res.text() : '';
  if (expect != null) {
    record(res.status === expect, `${method} ${path}`, `→ ${res.status}, wanted ${expect}`);
  }
  return { res, text, status: res.status };
}

/** Submits a real multipart/form-data POST, the way a browser does with a file input. */
async function multipart(path, fields, { origin = null } = {}) {
  const form = new FormData();
  for (const [k, v] of Object.entries(fields)) {
    if (v && v.blob) form.append(k, v.blob, v.name);
    else form.append(k, v);
  }
  const res = await fetch(`${BASE}${path}`, {
    method: 'POST',
    headers: { cookie, origin: origin ?? BASE },
    body: form,
    redirect: 'manual',
  });
  const text = res.headers.get('content-type')?.includes('text') ? await res.text() : '';
  return { res, text, status: res.status };
}

function csrfFrom(html) {
  const m = html.match(/name="_csrf" value="([^"]+)"/);
  return m ? m[1] : null;
}

console.log(`\nSmoke test against ${BASE}\n`);

/*
 * Up front, because several checks below depend on EMAIL being an address the
 * site already knows: that /forgot queues a message for it, and that asking to
 * join with it is silently suppressed.
 */
const admin = ensureTestAdmin();

/* ---------------------------------------------------------------- public */
console.log('Public pages');
for (const p of ['/', '/about', '/events', '/events/past', '/builds', '/contact', '/login', '/forgot', '/healthz', '/robots.txt', '/sitemap.xml', '/events/calendar.ics']) {
  await req(p, { expect: 200 });
}

// Detail pages, discovered from the index rather than hard-coded.
const { text: buildsHtml } = await req('/builds');
const buildSlugs = [...buildsHtml.matchAll(/href="[^"]*\/builds\/([a-z0-9-]+)"/g)].map((m) => m[1]);
const uniqueBuilds = [...new Set(buildSlugs)].slice(0, 4);
console.log(`\nBuild detail pages (${uniqueBuilds.length} found)`);
for (const slug of uniqueBuilds) await req(`/builds/${slug}`, { expect: 200 });

// A registration leads straight to the owner's name and address in the FAA
// registry, so signed-out visitors never see the Registration field: not on
// the index, the home page or any public build page. (An owner can still type
// one into a title or summary; that is their text and is not checked here.)
{
  const tails = all(`SELECT tail_number FROM builds WHERE tail_number IS NOT NULL AND tail_number <> ''`).map((b) => b.tail_number);
  const pages = [buildsHtml, (await req('/')).text];
  for (const slug of uniqueBuilds) pages.push((await req(`/builds/${slug}`)).text);
  const shown = (html, t) => html.includes(`>${t}</span>`) || />Reg\.<\/span>/.test(html);
  const leaked = tails.filter((t) => pages.some((html) => shown(html, t)));
  record(tails.length === 0 || leaked.length === 0, 'signed-out visitors never see an aircraft registration', leaked.length ? `-> ${leaked.join(', ')}` : '');
}

const { text: eventsHtml } = await req('/events');
const eventSlugs = [...new Set([...eventsHtml.matchAll(/href="[^"]*\/events\/([a-z0-9-]+)"/g)].map((m) => m[1]))]
  .filter((s) => s !== 'past')
  .slice(0, 4);
console.log(`\nEvent detail pages (${eventSlugs.length} found)`);
for (const slug of eventSlugs) await req(`/events/${slug}`, { expect: 200 });

/* ------------------------------------------------ search and sharing */
console.log('\nSearch engines and sharing');
{
  const prefix = config.basePath;
  const ld = (html) =>
    [...html.matchAll(/<script type="application\/ld\+json"[^>]*>([\s\S]*?)<\/script>/g)].map((m) => {
      try { return JSON.parse(m[1]); } catch { return { parseError: true }; }
    });
  const canonicalOf = (html) => html.match(/<link rel="canonical" href="([^"]+)"/)?.[1] ?? null;
  const titleOf = (html) => html.match(/<title>([^<]*)<\/title>/)?.[1] ?? '';

  const home = (await req('/')).text;
  record(canonicalOf(home) === `${config.site.baseUrl.replace(/\/+$/, '')}${prefix}/`, 'the home page names its canonical URL', `-> ${canonicalOf(home)}`);
  record(/South Albany Airport \(4B0\)/.test(titleOf(home)) && !/^Welcome/.test(titleOf(home)), 'the home title says who and where, not "Welcome"', `-> ${titleOf(home)}`);
  const homeLd = ld(home);
  record(homeLd.some((x) => x['@type'] === 'NGO' && x.address?.postalCode === config.site.airport.zip) && !homeLd.some((x) => x.parseError), 'the home page describes the chapter as structured data');
  record(/<h1>[\s\S]*Experimental Aircraft Association[\s\S]*<\/h1>/.test(home), 'the home H1 names the chapter, not only the slogan');
  record(!/trix/.test(home), 'public pages do not load the rich-text editor');
  record(home.includes('property="og:url"') && home.includes('property="og:image:alt"'), 'share tags include og:url and image alt text');

  // One address per page.
  let r = await req('/Events/?view=compact');
  record(r.status === 301 && (r.res.headers.get('location') ?? '').endsWith(`${prefix}/events?view=compact`), 'an uppercase or trailing-slash address redirects permanently to the clean one, keeping the query', `-> ${r.status} ${r.res.headers.get('location')}`);
  r = await req('/events?view=compact');
  record(Boolean(canonicalOf(r.text)?.endsWith(`${prefix}/events`)), 'a view switch is not part of the canonical address');
  r = await req('/events/past?year=2026');
  record(Boolean(canonicalOf(r.text)?.endsWith(`${prefix}/events/past?year=2026`)), 'the year filter is part of the past-events canonical address');
  r = await req('/reset/AbCdEf');
  record(r.status !== 301, 'token URLs are never lower-cased by the redirect', `-> ${r.status}`);
  r = await req('/no-such-page-anywhere');
  record(r.status === 404 && /name="robots" content="noindex"/.test(r.text) && !canonicalOf(r.text), 'a 404 page is noindex and names no canonical URL');
  r = await req('/favicon.ico');
  record(r.status === 301 && /\/assets\/img\/favicon\.png$/.test(r.res.headers.get('location') ?? ''), '/favicon.ico points at the real icon', `-> ${r.status}`);
  // req() only reads text/* bodies; the sitemap is application/xml.
  const sitemap = await (await fetch(`${BASE}/sitemap.xml`)).text();
  record(/<lastmod>\d{4}-\d{2}-\d{2}<\/lastmod>/.test(sitemap), 'the sitemap gives last-modified dates');

  // Events: a unique title, a description with the facts, and Event markup.
  if (eventSlugs[0]) {
    const ev = get('SELECT * FROM events WHERE slug = ?', [eventSlugs[0]]);
    const html = (await req(`/events/${ev.slug}`)).text;
    const e = ld(html).find((x) => x['@type'] === 'Event');
    record(Boolean(e) && e.name === ev.title && /^\d{4}-\d{2}-\d{2}(T\d{2}:\d{2}:\d{2}[+-]\d{2}:\d{2})?$/.test(e.startDate) && Boolean(e.location?.address), 'an event page carries Event markup with a local start time and an address', e ? `-> ${e.startDate}` : '');
    record(/\d{4} · EAA Chapter 1699$/.test(titleOf(html)), 'an event title includes its date, so two meetings never share one', `-> ${titleOf(html)}`);
    record(ld(html).some((x) => x['@type'] === 'BreadcrumbList'), 'and a breadcrumb trail');
  }

  // A hostile event title cannot close the JSON-LD script early.
  const stamp = Date.now();
  const nasty = `Fly-in </script><script>alert(1)</script> ${stamp}`;
  const evId = Number(run(
    `INSERT INTO events (slug, title, starts_at, kind, status, created_at, updated_at) VALUES (?, ?, ?, 'meeting', 'published', ?, ?)`,
    [`smoke-ld-${stamp}`, nasty, new Date(Date.now() + 5 * 86_400_000).toISOString(), new Date().toISOString(), new Date().toISOString()]
  ).lastInsertRowid);
  const nastyHtml = (await req(`/events/smoke-ld-${stamp}`)).text;
  const nastyLd = ld(nastyHtml).find((x) => x['@type'] === 'Event');
  record(nastyLd?.name === nasty && !nastyHtml.includes('<script>alert(1)'), 'markup in an event title stays inside the JSON-LD as text');
  run('DELETE FROM events WHERE id = ?', [evId]);

  // Build logs: Article markup, and every log photo described.
  if (uniqueBuilds[0]) {
    const html = (await req(`/builds/${uniqueBuilds[0]}`)).text;
    const a = ld(html).find((x) => x['@type'] === 'Article');
    record(Boolean(a?.headline) && Boolean(a?.datePublished) && a?.author?.['@type'] === 'Person', 'a build page carries Article markup');
    record(!/"lastName"|"familyName"/.test(JSON.stringify(a ?? {})), 'the markup names the builder no more fully than the page does');
    const slides = [...html.matchAll(/<div class="carousel-slide"[\s\S]*?<img[\s\S]*?alt="([^"]*)"/g)].map((m) => m[1]);
    record(slides.length === 0 || slides.every(Boolean), 'every build-log photo has alt text', `${slides.filter((x) => !x).length} of ${slides.length} empty`);
  }
}

/* --------------------------------------------------------- gated access */
console.log('\nAccess control (signed out)');
for (const p of ['/members', '/members/blog', '/members/locker', '/members/builds', '/members/directory', '/members/admin/members', '/members/admin/log']) {
  const { status } = await req(p);
  record(status === 302, `${p} redirects to login`, `→ ${status}`);
}

/* --------------------------------------------------------------- CSRF */
/* ------------------------------------------------------------ base path */
// Whether the site sits at a domain root or under a BASE_PATH prefix, every
// generated URL must carry that prefix -- otherwise the browser resolves
// assets against the domain root and the page arrives unstyled.
console.log('\nURL prefixing');
{
  const { text } = await req('/');
  // The app's own reading of BASE_PATH (trimmed, normalised), not a copy of it.
  const prefix = config.basePath;
  const cssHref = text.match(/href="([^"]*\/assets\/css\/site\.css[^"]*)"/)?.[1];
  record(Boolean(cssHref), 'the stylesheet is linked');
  if (cssHref) {
    record(
      cssHref.startsWith(`${prefix}/assets/`),
      `asset URLs carry the base path (${prefix || 'none'})`,
      `-> ${cssHref}`
    );
    const css = await req(prefix ? cssHref.slice(prefix.length) : cssHref);
    record(css.status === 200, 'the stylesheet actually loads', `-> ${css.status}`);
  }
  const navHref = text.match(/href="([^"]*)"[^>]*>\s*Upcoming Events/)?.[1];
  record(
    Boolean(navHref) && navHref.startsWith(`${prefix}/events`),
    'nav links carry the base path',
    `-> ${navHref}`
  );

  // Every internal href and form action on every page, checked in one sweep.
  // A form whose action is missing the prefix posts to nowhere, which looks
  // to a member like "saving is broken" -- and only under a prefix, so it is
  // easy to miss.
  const pages = ['/', '/events', '/builds', '/contact', '/join', '/login'];
  const unprefixed = [];
  for (const p of pages) {
    const html = (await req(p)).text;
    for (const m of html.matchAll(/(?:href|action)="(\/[^"]*)"/g)) {
      const url = m[1];
      if (url.startsWith('//')) continue;
      if (prefix && !url.startsWith(`${prefix}/`) && url !== prefix) unprefixed.push(`${p}: ${url}`);
    }
  }
  record(
    unprefixed.length === 0,
    'no internal link or form action is missing the base path',
    unprefixed.slice(0, 4).join(', ')
  );
}

console.log('\nCSRF');
{
  const { status, text } = await req('/contact', { method: 'POST', body: { name: 'Mallory', email: 'm@example.com', message: 'no token here at all' } });
  record(status === 403, 'POST without a CSRF token is rejected', `→ ${status}`);
  // The rejection happens before the auth middleware runs, so this also proves
  // the error page can render that early in the pipeline.
  record(text.includes('Not for you, sorry'), 'the 403 page renders properly');
}
{
  const { text } = await req('/contact');
  const token = csrfFrom(text);
  const { status } = await req('/contact', {
    method: 'POST',
    body: { _csrf: token, name: 'Priya Tester', email: 'priya@example.com', topic: 'General question', message: 'This is a genuine test message from the smoke suite.', rendered_at: String(Date.now() - 9000) },
  });
  record(status === 302, 'POST with a valid CSRF token succeeds', `→ ${status}`);
}
{
  // The origin check accepts declared public origins so the site works behind
  // a reverse proxy. An undeclared origin must still be refused, even with a
  // valid CSRF token -- otherwise that allowance has quietly disabled it.
  const { text } = await req('/contact');
  const { status } = await req('/contact', {
    method: 'POST',
    origin: 'https://evil.example.com',
    body: { _csrf: csrfFrom(text), name: 'Mallory', email: 'm@example.com', topic: 'General question', message: 'Submitted from an origin the site has never heard of.', rendered_at: String(Date.now() - 9000) },
  });
  record(status === 403, 'POST from an undeclared origin is refused', `→ ${status}`);
}

/* ------------------------------------------------------------- mail queue */
console.log('\nOutbound mail is queued, not sent in-request');
{
  // The contact form above generated a notification. It must exist as a queued
  // row, which is what proves the route handed delivery to the background
  // worker instead of waiting on a relay.
  //
  // This matters beyond tidiness. Sending inside the request makes a relay
  // outage look like a broken form, and on /forgot it turns the deliberately
  // identical responses into an account-enumeration oracle: only a registered
  // address attempts delivery, so only a registered address can fail.
  const queued = get(
    `SELECT id, sent_at, error FROM email_outbox
      WHERE subject LIKE '%Priya Tester%' ORDER BY id DESC LIMIT 1`
  );
  record(!!queued, 'the contact notification reached the outbox');
  const html = [
    contactNotificationEmail({ name: 'A <b>', email: 'a@example.com', topic: '', message: '<i>hi</i>' }).html,
    contactReplyEmail({ name: 'A <b>', topic: '', body: '<i>hi</i>', signedBy: 'Pat', original: '<i>hi</i>' }).html,
    formatReport({ status: 'PROBLEM', generatedAt: new Date().toISOString(), backup: { ok: false, problem: '<i>hi</i>' }, warnings: [], newToday: {}, database: { bytes: 1 }, uploads: { files: 0, bytes: 0 } }).html,
  ];
  record(html.every((h) => h.includes('<meta name="color-scheme" content="light only">') && h.includes('<body style="margin:0; padding:0; background:#ffffff;') && h.includes('&lt;i&gt;hi') && !/<i>|<b>/.test(h)),
    'contact mail and the backup report have an HTML copy too: white, asking to stay light, and escaped');

  const before = get('SELECT COUNT(*) AS n FROM email_outbox').n;
  const { text } = await req('/forgot');
  const reset = await req('/forgot', {
    method: 'POST',
    body: { _csrf: csrfFrom(text), email: EMAIL },
  });
  const after = get('SELECT COUNT(*) AS n FROM email_outbox').n;
  record(reset.status === 302, 'a reset request for a known address succeeds', `→ ${reset.status}`);
  record(after === before + 1, 'it queued exactly one message', `${before} → ${after}`);

  // Same request for an address with no account: same answer, no mail.
  const { text: t2 } = await req('/forgot');
  const unknown = await req('/forgot', {
    method: 'POST',
    body: { _csrf: csrfFrom(t2), email: `nobody.${Date.now()}@example.com` },
  });
  const after2 = get('SELECT COUNT(*) AS n FROM email_outbox').n;
  record(
    unknown.status === reset.status &&
      unknown.res.headers.get('location') === reset.res.headers.get('location'),
    'an unknown address gets an identical response',
    `${unknown.status} vs ${reset.status}`
  );
  record(after2 === after, 'and generates no mail', `${after} → ${after2}`);
}

/* ------------------------------------------------- membership requests */
console.log('\nMembership requests');
const APPLICANT = `smoke.applicant.${Math.floor(process.uptime() * 1000)}@example.com`;
{
  const { text, status } = await req('/join');
  record(status === 200 && text.includes('Request an account'), 'request form renders', `→ ${status}`);

  const sent = await req('/join', {
    method: 'POST',
    body: {
      _csrf: csrfFrom(text),
      first_name: 'Smoke',
      last_name: 'Applicant',
      email: APPLICANT,
      message: 'Submitted automatically by the smoke test suite. Safe to decline.',
      rendered_at: String(Date.now() - 9000),
    },
  });
  record(sent.status === 302, 'request accepted', `→ ${sent.status}`);

  // A second request for the same address must look identical from outside,
  // so the form cannot be used to discover who has already applied.
  const again = await req('/join');
  const dupe = await req('/join', {
    method: 'POST',
    body: {
      _csrf: csrfFrom(again.text),
      first_name: 'Smoke',
      last_name: 'Applicant',
      email: APPLICANT,
      message: 'Same address again — the response must be indistinguishable.',
      rendered_at: String(Date.now() - 9000),
    },
  });
  record(dupe.status === 302, 'duplicate request answered identically', `→ ${dupe.status}`);

  // An address that already has an account must also be indistinguishable.
  const known = await req('/join');
  const existing = await req('/join', {
    method: 'POST',
    body: {
      _csrf: csrfFrom(known.text),
      first_name: 'Gary',
      last_name: 'Jones',
      email: EMAIL,
      message: 'An address that already belongs to a member — must not leak that.',
      rendered_at: String(Date.now() - 9000),
    },
  });
  record(existing.status === 302, 'existing-member address answered identically', `→ ${existing.status}`);

  const short = await req('/join');
  const invalid = await req('/join', {
    method: 'POST',
    body: { _csrf: csrfFrom(short.text), first_name: 'X', last_name: 'Y', email: 'nope', message: 'too short', rendered_at: String(Date.now() - 9000) },
  });
  record(invalid.status === 400, 'invalid request rejected', `→ ${invalid.status}`);
}

/* ------------------------------------------------------- password reset */
console.log('\nPassword reset → login');
const rawToken = Users.createPasswordResetToken(admin.id);

{
  const { text, status } = await req(`/reset/${rawToken}`);
  record(status === 200 && text.includes('Choose a new password'), 'reset form renders for a valid token', `→ ${status}`);
  const token = csrfFrom(text);

  // A weak password must be rejected without consuming the reset token.
  const weak = await req(`/reset/${rawToken}`, { method: 'POST', body: { _csrf: token, password: 'password123', confirm: 'password123' } });
  record(weak.status === 400, 'weak password rejected', `→ ${weak.status}`);

  const retry = await req(`/reset/${rawToken}`);
  record(retry.status === 200, 'token still valid after a rejected attempt', `→ ${retry.status}`);

  const good = await req(`/reset/${rawToken}`, { method: 'POST', body: { _csrf: csrfFrom(retry.text), password: PASSWORD, confirm: PASSWORD } });
  record(good.status === 200 && good.text.includes('Password updated'), 'strong password accepted', `→ ${good.status}`);

  const reuse = await req(`/reset/${rawToken}`);
  record(reuse.status === 400, 'token cannot be reused', `→ ${reuse.status}`);
}

{
  const { text } = await req('/login');
  const token = csrfFrom(text);
  const bad = await req('/login', { method: 'POST', body: { _csrf: token, email: EMAIL, password: 'not-the-password-at-all' } });
  record(bad.status === 401, 'wrong password rejected', `→ ${bad.status}`);

  const fresh = await req('/login');
  const ok = await req('/login', { method: 'POST', body: { _csrf: csrfFrom(fresh.text), email: EMAIL, password: PASSWORD } });
  record(ok.status === 302, 'correct password signs in', `→ ${ok.status}`);
}

/* -------------------------------------------------------- members area */
console.log('\nMembers area (signed in as admin)');
for (const p of ['/members', '/members/blog', '/members/locker', '/members/locker/new', '/members/locker/requests', '/members/builds', '/members/builds/new', '/members/directory', '/members/account', '/members/admin/events', '/members/admin/events/new', '/members/admin/members', '/members/admin/messages', '/members/admin/stats', '/members/admin/log']) {
  await req(p, { expect: 200 });
}

// Member-only build should now be visible.
{
  const { text } = await req('/builds');
  record(text.includes('Members only'), 'members-only build visible once signed in');
  const tails = all(`SELECT tail_number FROM builds WHERE tail_number IS NOT NULL AND tail_number <> ''`).map((b) => b.tail_number);
  record(tails.length === 0 || tails.some((t) => text.includes(`>${t}</span>`)), 'members still see registrations once signed in');
}

// Tool + blog detail pages.
{
  const { text } = await req('/members/locker');
  const ids = [...new Set([...text.matchAll(/href="[^"]*\/members\/locker\/(\d+)"/g)].map((m) => m[1]))].slice(0, 3);
  console.log(`\nTool detail pages (${ids.length})`);
  for (const id of ids) await req(`/members/locker/${id}`, { expect: 200 });
}
{
  const { text } = await req('/members/blog');
  const slugs = [...new Set([...text.matchAll(/href="[^"]*\/members\/blog\/([a-z0-9-]+)"/g)].map((m) => m[1]))]
    .filter((s) => s !== 'new')
    .slice(0, 3);
  console.log(`\nBlog post pages (${slugs.length})`);
  for (const slug of slugs) await req(`/members/blog/${slug}`, { expect: 200 });
}

/* -------------------------------------------------------------- media */
console.log('\nMedia route');
{
  const { text } = await req('/builds');
  const m = text.match(/src="[^"]*(\/media\/builds\/[^"]+\.webp)"/);
  if (m) {
    const { res } = await req(m[1]);
    record(res.status === 200 && res.headers.get('content-type') === 'image/webp', 'public build image served as image/webp');
  } else {
    record(false, 'found a build image to fetch');
  }
  const traversal = await req('/media/../../server.js');
  record(traversal.status === 404 || traversal.status === 400, 'path traversal blocked', `→ ${traversal.status}`);
  const nonWebp = await req('/media/tools/evil.html');
  record(nonWebp.status === 404, 'non-webp paths refused', `→ ${nonWebp.status}`);
}

/* --------------------------------------------------------------- write */
console.log('\nWrite operations');
{
  const { text } = await req('/members/builds/new');
  const token = csrfFrom(text);
  const created = await req('/members/builds/new', {
    method: 'POST',
    body: {
      _csrf: token,
      title: 'Smoke Test Project',
      aircraft_type: 'Piper J-3 Cub',
      build_kind: 'restoration',
      status: 'building',
      percent_complete: '15',
      visibility: 'public',
      summary: 'Created by the smoke test suite.',
      body_md: 'A test project created automatically. Safe to delete.',
    },
  });
  record(created.status === 302, 'create a build log', `→ ${created.status}`);

  const list = await req('/members/builds');
  record(list.text.includes('Smoke Test Project'), 'new build appears in the members list');
}
{
  const { text } = await req('/members/locker/new');
  const created = await req('/members/locker/new', {
    method: 'POST',
    body: {
      _csrf: csrfFrom(text),
      name: 'Smoke Test Wrench',
      condition: 'good',
      availability: 'available',
      description: 'Created by the smoke test suite.',
      location_label: 'Nowhere in particular',
    },
  });
  record(created.status === 302, 'create a tool listing', `→ ${created.status}`);
}

/* ------------------------------------------- uploads, CSRF and rich text */
console.log('\nUpload forms and rich text');
{
  // Upload forms submit as multipart/form-data, which express.urlencoded does
  // not parse -- so the CSRF token is only readable after multer has run. If
  // that check is not wired in after multer, every upload form breaks (or,
  // worse, goes unchecked).
  const { text } = await req('/members/locker/new');
  const token = csrfFrom(text);

  const noToken = await multipart('/members/locker/new', {
    name: 'Smoke Multipart No Token',
    condition: 'good',
    availability: 'available',
  });
  record(noToken.status === 403, 'multipart POST without a CSRF token is refused', `→ ${noToken.status}`);

  const withToken = await multipart('/members/locker/new', {
    _csrf: token,
    name: 'Smoke Multipart Tool',
    condition: 'good',
    availability: 'available',
    description: '<p>Bench notes</p>',
    description_format: 'html',
  });
  record(withToken.status === 302, 'multipart POST with a valid token succeeds', `→ ${withToken.status}`);

  // The rich editor posts HTML. It is sanitised before conversion, so script
  // and event handlers can never reach the stored markdown.
  const fresh = await req('/members/locker/new');
  const evil = await multipart('/members/locker/new', {
    _csrf: csrfFrom(fresh.text),
    name: 'Smoke Rich Text Tool',
    condition: 'good',
    availability: 'available',
    description:
      '<p><strong>Bold</strong> and <em>italic</em></p>' +
      '<script>alert(1)</script>' +
      '<img src=x onerror=alert(2)>' +
      '<a href="javascript:alert(3)">bad link</a>' +
      '<ul><li>a list item</li></ul>',
    description_format: 'html',
  });
  record(evil.status === 302, 'rich-text submission accepted', `→ ${evil.status}`);

  const listing = await req('/members/locker?q=Smoke%20Rich%20Text%20Tool');
  const id = listing.text.match(/href="[^"]*\/members\/locker\/(\d+)"/)?.[1];
  if (id) {
    const page = await req(`/members/locker/${id}`);
    // Look for the injected payload specifically -- the page legitimately
    // contains <script src> tags for the site's own JavaScript.
    record(!page.text.includes('alert(1)'), 'the injected <script> body never reaches the page');
    record(!/<script>\s*alert/i.test(page.text), 'no inline <script> survives');
    record(!page.text.includes('alert(2)') && !/onerror\s*=/i.test(page.text), 'no event-handler attribute survives');
    record(!page.text.includes('javascript:'), 'no javascript: URL survives');
    record(/<strong>Bold<\/strong>/.test(page.text), 'formatting the member asked for is kept');
    record(/<li>a list item<\/li>/.test(page.text), 'lists survive the HTML-to-markdown round trip');

    // Clean up both tools this section created.
    for (const name of ['Smoke Rich Text Tool', 'Smoke Multipart Tool']) {
      const found = await req(`/members/locker?q=${encodeURIComponent(name)}`);
      const toolId = found.text.match(/href="[^"]*\/members\/locker\/(\d+)"/)?.[1];
      if (!toolId) continue;
      const form = await req(`/members/locker/${toolId}/edit`);
      await req(`/members/locker/${toolId}/delete`, { method: 'POST', body: { _csrf: csrfFrom(form.text) } });
    }
  } else {
    record(false, 'found the rich-text tool to inspect');
  }
}

/* ------------------------------------------- application review (admin) */
console.log('\nApplication review');
{
  const { text, status } = await req('/members/admin/applications');
  record(status === 200, 'GET /members/admin/applications', `→ ${status}`);
  record(text.includes(APPLICANT), 'the smoke applicant is in the queue');
  // The earlier request submitted against the admin's own address must have
  // been dropped, not queued, so the form cannot be used to spam the queue.
  record(!text.includes(EMAIL), 'a request for an existing member never reaches the queue');

  const id = text.match(new RegExp(`applications/(\\d+)/decline`))?.[1];
  if (id) {
    // Decline rather than approve, so the suite never creates a real account.
    const done = await req(`/members/admin/applications/${id}/decline`, {
      method: 'POST',
      body: { _csrf: csrfFrom(text), note: 'Automated smoke test record.', notify: '' },
    });
    record(done.status === 302, 'decline a request', `→ ${done.status}`);

    const after = await req(`/members/admin/applications/${id}/decline`, {
      method: 'POST',
      body: { _csrf: csrfFrom((await req('/members/admin/applications')).text), note: '', notify: '' },
    });
    record(after.status === 302, 'a reviewed request cannot be reviewed twice', `→ ${after.status}`);
  } else {
    record(false, 'find a pending request to review');
  }
}

/* ------------------------------------------------------------- cleanup */
// The suite must leave the demo data exactly as it found it, so the records
// it just created are removed through the real delete routes.
console.log('\nMember administration');
{
  // A throwaway member, edited and then removed through the admin forms.
  const temp = Users.createUser({
    email: `smoke.temp.${Date.now()}@example.com`,
    firstName: 'Temp',
    lastName: 'Membr',
    role: 'member',
    status: 'pending',
  });
  const editPath = `/members/admin/members/${temp.id}/edit`;
  let page = await req(editPath);
  record(page.status === 200 && /Remove this member/.test(page.text), 'a member can be opened for editing', `-> ${page.status}`);

  let res = await req(editPath, {
    method: 'POST',
    body: { _csrf: csrfFrom(page.text), first_name: 'Temp', last_name: 'Member', email: temp.email, phone: '', eaa_number: '' },
  });
  record(res.status === 302 && Users.findById(temp.id)?.last_name === 'Member', 'a mistyped name can be corrected', `-> ${res.status}`);

  res = await req(editPath, {
    method: 'POST',
    body: { _csrf: csrfFrom(page.text), first_name: 'Temp', last_name: 'Member', email: EMAIL },
  });
  record(res.status === 400 && /already uses that address/.test(res.text), "another member's email is refused", `-> ${res.status}`);

  // Re-invite from the People tab: sent in the background (no reload, so the
  // admin keeps their place), then the row shows it was sent and how long the
  // link lasts, so nobody is invited twice by mistake.
  {
    const rowOf = (html) => (html.match(new RegExp(`<tr id="member-${temp.id}"[\\s\\S]*?</tr>`)) || [''])[0];
    let people = await req('/members/admin/members');
    let row = rowOf(people.text);
    record(/>Re-invite</.test(row) && !/Invited ✓/.test(row) && /data-invite-left\s+hidden/.test(row), 'Re-invite: a member with no open invitation shows a plain Re-invite button');
    const resendPath = `/members/admin/members/${temp.id}/resend`;
    const bg = await fetch(`${BASE}${resendPath}`, {
      method: 'POST',
      headers: { cookie, origin: BASE, 'x-requested-with': 'fetch', accept: 'application/json', 'content-type': 'application/x-www-form-urlencoded' },
      body: new URLSearchParams({ _csrf: csrfFrom(people.text) }).toString(),
    });
    const data = await bg.json().catch(() => ({}));
    record(bg.status === 200 && data.ok === true && Number(data.daysLeft) > 0 && /New invitation sent/.test(data.message || ''), 'Re-invite: sent in the background, answered in JSON with the days left', `-> ${bg.status}`);
    people = await req('/members/admin/members');
    row = rowOf(people.text);
    record(/Invited ✓/.test(row) && /btn-sent/.test(row) && />\d+ days? left</.test(row) && /data-resend-days="\d+"/.test(row), 'Re-invite: after sending, the row says Invited ✓ with the days left (and asks before another)');
    const plain = await req(resendPath, { method: 'POST', body: { _csrf: csrfFrom(people.text) } });
    record(plain.status === 302 && (plain.res.headers.get('location') || '').endsWith(`#member-${temp.id}`), 'Re-invite without JavaScript returns to the same row', `-> ${plain.status} ${plain.res.headers.get('location')}`);
  }

  const deletePath = `/members/admin/members/${temp.id}/delete`;
  await req(deletePath, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(Boolean(Users.findById(temp.id)), 'removal needs the confirmation box');
  await req(deletePath, { method: 'POST', body: { _csrf: csrfFrom(page.text), confirm: 'remove' } });
  record(!Users.findById(temp.id), 'with it ticked, the member is removed');
  if (Users.findById(temp.id)) run('DELETE FROM users WHERE id = ?', [temp.id]);
}

console.log('\nOffices and email preferences');
{
  const mk = (tag, status = 'active') =>
    Users.createUser({ email: `smoke.office.${tag}.${Date.now()}@example.com`, firstName: 'Off', lastName: tag, role: 'member', status });
  const one = mk('one');
  const two = mk('two');
  const idle = mk('idle', 'pending');
  const benched = mk('benched', 'suspended');
  const heldBefore = Users.listBoard().find((u) => u.board_role === 'president');
  const page = await req('/members/admin/members');
  const token = csrfFrom(page.text);
  // The People list can be filtered as you type (site.js, shared with the directory).
  const oneRow = new RegExp(`<tr id="member-${one.id}" data-filter-item\\s+data-filter-role="member"\\s+data-filter-board="none"\\s+data-filter-text="[^"]*${one.email.replace(/[.]/g, '\\.')}[^"]*"`);
  record(/id="member-filter"[^>]*data-filter-input/.test(page.text) && /<tbody data-filter-list>/.test(page.text) && oneRow.test(page.text), 'People has a find-as-you-type box that matches names and emails');
  record(/data-filter-select="role"/.test(page.text) && /data-filter-select="board"[\s\S]*?<option value="board_member">/.test(page.text) && /data-filter-board="board president"/.test(page.text) === Boolean(Users.listBoard().find((u) => u.board_role === 'president')), 'and Role and Board dropdowns that filter by each row\'s role and seat');
  // Office is set on the member's edit form, along with their details.
  const setOffice = async (id, office) => {
    const m = Users.findById(id);
    const formPage = await req(`/members/admin/members/${id}/edit`);
    record(/name="office"/.test(formPage.text), `the edit form for ${m.last_name} has an Office field`);
    return req(`/members/admin/members/${id}/edit`, {
      method: 'POST',
      body: { _csrf: csrfFrom(formPage.text), first_name: m.first_name, last_name: m.last_name, email: m.email, phone: '', eaa_number: '', office },
    });
  };

  let res = await setOffice(one.id, 'president');
  record(res.status === 302 && Users.findById(one.id).board_role === 'president', 'an admin can name the president', `-> ${res.status}`);
  record(Users.canApprove(Users.findById(one.id)), 'the president can approve');
  const dir = await req('/members/directory');
  record(/pill-green">\s*President\s*</.test(dir.text), "the directory shows the president's office");

  res = await setOffice(two.id, 'president');
  record(Users.findById(two.id).board_role === 'president' && Users.findById(one.id).board_role === null, 'naming a new president releases the old one');

  await setOffice(two.id, 'treasurer');
  record(Users.findById(two.id).board_role === 'treasurer' && !Users.canApprove(Users.findById(two.id)), 'the treasurer is an officer but cannot approve');

  res = await setOffice(one.id, 'emperor');
  record(res.status === 400 && Users.findById(one.id).board_role === null, 'an unknown office is refused', `-> ${res.status}`);

  // The board is set up before everyone has accepted their invitation.
  res = await setOffice(idle.id, 'board_member');
  record(res.status === 302 && Users.findById(idle.id).board_role === 'board_member', 'a member who has not signed up yet can be given a board seat', `-> ${res.status}`);
  record(!Users.listBoard().some((u) => u.id === idle.id), 'but is not listed with the active board until they sign in');
  await setOffice(idle.id, '');
  res = await setOffice(benched.id, 'board_member');
  record(res.status === 400 && Users.findById(benched.id).board_role === null && /suspended member cannot take a board seat/.test(res.text), 'a suspended member cannot take a board seat', `-> ${res.status}`);

  await setOffice(two.id, '');
  record(Users.findById(two.id).board_role === null, 'an office can be cleared');

  const acct = await req('/members/account');
  record(/Email from the chapter/.test(acct.text) && /name="mail_newsletter"[^>]*checked/.test(acct.text), 'account page lists email preferences, all on by default');
  res = await req('/members/account/mail', { method: 'POST', body: { _csrf: csrfFrom(acct.text), mail_newsletter: '1' } });
  const me = Users.findByEmail(EMAIL);
  record(res.status === 302 && me.mail_newsletter === 1 && me.mail_meeting_notices === 0 && me.mail_reminders === 0, 'unticked categories are switched off', `-> ${res.status}`);
  record(!Users.mailRecipients('mail_reminders').some((r) => r.email === EMAIL) && Users.mailRecipients('mail_newsletter').some((r) => r.email === EMAIL), 'opted-out members drop out of that category only');
  await req('/members/account/mail', { method: 'POST', body: { _csrf: csrfFrom(acct.text), mail_newsletter: '1', mail_meeting_notices: '1', mail_reminders: '1' } });

  for (const u of [one, two, idle, benched]) run('DELETE FROM users WHERE id = ?', [u.id]);
  if (heldBefore) Users.setBoardRole(heldBefore.id, 'president');
}

console.log('\nMessages between members');
{
  const stamp = Date.now();
  const mk = (tag, { share = 0, accept = 1, status = 'active' } = {}) => {
    const u = Users.createUser({ email: `smoke.msg.${tag}.${stamp}@example.com`, firstName: 'Msg', lastName: `${tag}${stamp}`, role: 'member', status });
    run('UPDATE users SET share_email = ?, accept_messages = ? WHERE id = ?', [share, accept, u.id]);
    return Users.findById(u.id);
  };
  const hidden = mk('hidden');
  const shares = mk('shares', { share: 1 });
  const closed = mk('closed', { accept: 0 });
  const pending = mk('pending', { status: 'pending' });
  const me = Users.findByEmail(EMAIL);
  const linkTo = (u) => `/members/directory/${u.id}/message`;

  const dir = await req('/members/directory');
  record(dir.text.includes(linkTo(hidden)), 'the directory offers a message link for a member who hides their email');
  record(!dir.text.includes(linkTo(shares)), 'no message link for a member who shows their email');
  record(!dir.text.includes(linkTo(closed)), 'no message link for a member who switched messages off');
  record(!dir.text.includes(hidden.email) && !dir.text.includes(closed.email), 'hidden addresses are not in the directory page');
  record(/data-view-toggle data-view-key="eaa1699.directory.view"/.test(dir.text), 'the directory has its own cards/compact toggle');
  record(/data-filter hidden/.test(dir.text) && /data-filter-input/.test(dir.text), 'the directory has a filter box, hidden until JavaScript shows it');
  const filterTexts = [...dir.text.matchAll(/data-filter-text="([^"]*)"/g)].map((m) => m[1]);
  // Every active member's real address and phone, shared or not, must be absent from what the filter matches.
  const contacts = Users.listMembers({ status: 'active' }).flatMap((u) => [u.email, u.phone].filter(Boolean).map((v) => String(v).toLowerCase()));
  const leaked = filterTexts.filter((t) => contacts.some((c) => t.includes(c)));
  record(
    filterTexts.length > 0 && filterTexts.some((t) => t.includes(hidden.last_name.toLowerCase())) && !leaked.length,
    'the filter matches names but never carries an email address or phone number',
    JSON.stringify(leaked.slice(0, 3))
  );

  await req(linkTo(shares), { expect: 404 });
  await req(linkTo(closed), { expect: 404 });
  await req(linkTo(pending), { expect: 404 });
  await req(linkTo(me), { expect: 404 });
  const form = await req(linkTo(hidden), { expect: 200 });
  record(!form.text.includes(hidden.email), "the message form does not show the recipient's address");
  const token = csrfFrom(form.text);

  const bad = await req(linkTo(hidden), { method: 'POST', body: { _csrf: token, subject: 'Hi', message: 'short' } });
  record(bad.status === 400 && !bad.text.includes(hidden.email), 'a too-short message is refused without revealing the address', `-> ${bad.status}`);

  const noCsrf = await req(linkTo(hidden), { method: 'POST', body: { subject: 'Hello there', message: 'This one has no CSRF token.' } });
  record(noCsrf.status === 403, 'sending needs a CSRF token', `-> ${noCsrf.status}`);

  const subject = `Smoke message ${stamp}\r\nBcc: someone@example.org`;
  const sent = await req(linkTo(hidden), {
    method: 'POST',
    body: { _csrf: token, subject, message: 'Any chance of a ride to the fly-in on Saturday?', send_copy: '1' },
  });
  record(sent.status === 302, 'a message can be sent', `-> ${sent.status}`);
  const mail = get('SELECT * FROM email_outbox WHERE to_addr = ? ORDER BY id DESC LIMIT 1', [hidden.email]);
  record(Boolean(mail) && mail.reply_to === EMAIL, 'it goes to the recipient with Reply-To set to the sender');
  record(Boolean(mail) && mail.body_text.includes(EMAIL) && mail.body_html.includes(EMAIL), "the sender's address is also in the body, for mail apps that ignore Reply-To");
  record(Boolean(mail) && !/[\r\n]/.test(mail.subject) && mail.subject.includes(`Smoke message ${stamp} Bcc:`), 'the subject is flattened to one line');
  const copy = get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject LIKE ? ORDER BY id DESC LIMIT 1', [EMAIL, 'Copy: your message%']);
  record(Boolean(copy) && !copy.body_text.includes(hidden.email) && !copy.body_html.includes(hidden.email) && !copy.reply_to, "the sender's copy never contains the recipient's address");
  const after = await req('/members/directory');
  record(/on its way to/.test(after.text) && !after.text.includes(hidden.email), 'the sender is told it went, and still never sees the address');
  record(Boolean(get("SELECT 1 AS x FROM audit_log WHERE action = 'member.message.sent' AND entity_id = ?", [String(hidden.id)])), 'the activity log records who wrote to whom');
  record(Boolean(get('SELECT 1 AS x FROM member_messages WHERE sender_id = ? AND recipient_id = ?', [me.id, hidden.id])), 'the send is counted for rate limiting');

  // Two more to the same person are allowed; the fourth in a day is not.
  for (let i = 0; i < 2; i++) {
    await req(linkTo(hidden), { method: 'POST', body: { _csrf: token, subject: `Again ${i}`, message: 'Following up on the fly-in question.' } });
  }
  const before = get('SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr = ?', [hidden.email]).n;
  const fourth = await req(linkTo(hidden), { method: 'POST', body: { _csrf: token, subject: 'Once more', message: 'Following up on the fly-in question.' } });
  const afterN = get('SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr = ?', [hidden.email]).n;
  record(fourth.status === 429 && afterN === before && /chance to reply/.test(fourth.text), 'too many messages to one member in a day are refused', `-> ${fourth.status}`);

  // The account setting switches it off.
  run('UPDATE users SET accept_messages = 1, share_email = 0 WHERE id = ?', [me.id]);
  const acct = await req('/members/account');
  record(/name="accept_messages"[^>]*checked/.test(acct.text), 'the account page has the messages setting, on by default');
  const saved = await req('/members/account', { method: 'POST', body: { _csrf: csrfFrom(acct.text), display_name: '', phone: '', share_phone: '1' } });
  record(saved.status === 302 && Users.findById(me.id).accept_messages === 0, 'unticking it switches messages off', `-> ${saved.status}`);
  record(!Users.findById(me.id).share_email, 'and leaves the other settings as submitted');
  run('UPDATE users SET accept_messages = 1, share_email = 1 WHERE id = ?', [me.id]);

  for (const u of [hidden, shares, closed, pending]) {
    run('DELETE FROM email_outbox WHERE to_addr = ?', [u.email]);
    run('DELETE FROM users WHERE id = ?', [u.id]);
  }
  run("DELETE FROM email_outbox WHERE to_addr = ? AND subject LIKE 'Copy: your message%'", [EMAIL]);
}

console.log('\nChapter documents');
{
  const stamp = Date.now();
  const pdf = (body) => Buffer.from(`%PDF-1.4\n% ${body}\n%%EOF\n`);
  const upload = (name, buf, type = 'application/octet-stream') => ({ blob: new Blob([buf], { type }), name });
  const goodPdf = pdf(`minutes ${stamp}`);
  const title = `Smoke minutes ${stamp}`;
  const oldRole = admin.role;
  const oldOffice = Users.findById(admin.id).board_role;
  const vp = Users.createUser({ email: `smoke.vp.${stamp}@example.com`, firstName: 'Vee', lastName: 'Pee', role: 'member', status: 'active' });
  const heldVp = Users.listBoard().find((u) => u.board_role === 'vice_president' && u.id !== vp.id);
  const heldPres = Users.listBoard().find((u) => u.board_role === 'president');
  Users.setBoardRole(vp.id, 'vice_president');
  Users.setBoardRole(admin.id, null);

  const boardPage = () => req('/members/documents/board');
  const create = async (name, buf, extra = {}) => {
    const form = await req('/members/documents/board/new');
    return multipart('/members/documents/board', {
      _csrf: csrfFrom(form.text), kind: 'minutes', title, meeting_date: '2026-11-12', note: 'n', ...extra, file: upload(name, buf),
    });
  };

  // Being an administrator does not open the board's papers.
  let r = await boardPage();
  record(r.status === 403, 'an administrator who is not an officer cannot open the board workspace', `-> ${r.status}`);
  r = await req('/members/documents/board/new');
  record(r.status === 403, 'a non-officer cannot open the add form', `-> ${r.status}`);
  const formPage = await req('/members/documents');
  r = await multipart('/members/documents/board', { _csrf: csrfFrom(formPage.text), kind: 'minutes', title, file: upload('a.pdf', goodPdf) });
  record(r.status === 403 && !get('SELECT id FROM documents WHERE title = ?', [title]), 'a non-officer cannot add a document', `-> ${r.status}`);

  // An ordinary member cannot see the workspace at all.
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  r = await boardPage();
  record(r.status === 403, 'an ordinary member cannot open the board workspace', `-> ${r.status}`);
  r = await req('/members/documents');
  record(r.status === 200, 'but can open the archive', `-> ${r.status}`);
  run("UPDATE users SET role = ? WHERE id = ?", [oldRole, admin.id]);

  // The secretary adds documents.
  Users.setBoardRole(admin.id, 'secretary');
  const bad = [
    ['a pdf that is not one', 'fake.pdf', Buffer.from('MZ not a pdf at all')],
    ['an old Word file', 'old.docx', Buffer.concat([Buffer.from([0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1]), Buffer.alloc(64)])],
    ['a macro-enabled file', 'macro.docx', Buffer.concat([Buffer.from([0x50, 0x4b, 0x03, 0x04]), Buffer.from('word/document.xml vbaProject.bin')])],
    ['a script', 'run.sh', Buffer.from('#!/bin/sh\necho hi\n')],
    ['an image named as a pdf', 'pic.pdf', Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0])],
  ];
  for (const [what, name, buf] of bad) {
    r = await create(name, buf);
    record(r.status === 400 && !get('SELECT id FROM documents WHERE title = ?', [title]), `${what} is refused`, `-> ${r.status}`);
  }
  r = await create('minutes.pdf', goodPdf);
  const doc = get('SELECT * FROM documents WHERE title = ?', [title]);
  record(r.status === 302 && doc?.status === 'draft', 'a PDF is accepted as a draft', `-> ${r.status}`);
  const v1 = doc && get('SELECT * FROM document_versions WHERE document_id = ? AND number = 1', [doc.id]);
  const onDisk = v1 && documentPath(v1.stored_name);
  record(v1 && fs.existsSync(onDisk) && v1.sha256 === crypto.createHash('sha256').update(goodPdf).digest('hex') && /^[a-f0-9]{32}$/.test(v1.stored_name), 'it is stored under a random name with its SHA-256');

  // Before approval, members see nothing of it.
  r = await req(`/members/documents/${doc.id}/download`);
  record(r.status === 404, 'an unpublished document cannot be downloaded through the member route', `-> ${r.status}`);
  r = await req('/members/documents');
  record(!r.text.includes(title), 'it is not in the members archive');

  // Review: the secretary cannot approve.
  const page = await req(`/members/documents/${doc.id}`);
  r = await req(`/members/documents/${doc.id}/submit`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(Docs_status(doc.id) === 'in_review', 'sending for review moves it to in review');
  record(Boolean(get('SELECT 1 AS x FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [vp.email, `%${title}%`])), 'the Vice President is emailed');
  r = await req(`/members/documents/${doc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(page.text), version: '1', decision: 'approved' } });
  record(r.status === 403 && Docs_status(doc.id) === 'in_review', 'the secretary cannot approve', `-> ${r.status}`);

  // A correction mid-review takes the old version's place, so nobody is stuck waiting on the approvers.
  // A separate document, so the one above carries on through approval untouched.
  const fixTitle = `${title} replaced`;
  const fixForm = await req('/members/documents/board/new');
  await multipart('/members/documents/board', { _csrf: csrfFrom(fixForm.text), kind: 'other', title: fixTitle, note: 'n', file: upload('guide.pdf', pdf(`g1 ${stamp}`)) });
  const fix = get('SELECT * FROM documents WHERE title = ?', [fixTitle]);
  let fp = await req(`/members/documents/${fix.id}`);
  await req(`/members/documents/${fix.id}/submit`, { method: 'POST', body: { _csrf: csrfFrom(fp.text) } });
  fp = await req(`/members/documents/${fix.id}`);
  record(Docs_status(fix.id) === 'in_review' && fp.text.includes('Upload a replacement') && fp.text.includes(`/members/documents/${fix.id}/withdraw`), 'while it is in review, an officer is offered a replacement upload and Withdraw');
  r = await multipart(`/members/documents/${fix.id}/versions`, { _csrf: csrfFrom(fp.text), file: upload('guide-v2.pdf', pdf(`g2 ${stamp}`)), note: 'fixed a typo' });
  const fix2 = get('SELECT * FROM document_versions WHERE document_id = ? AND number = 2', [fix.id]);
  record(r.status === 302 && Docs_status(fix.id) === 'in_review' && fix2?.submitted_by === admin.id, 'a version uploaded mid-review replaces the one under review and stays in review', `-> ${r.status}`);
  record(Boolean(get('SELECT 1 AS x FROM email_outbox WHERE to_addr = ? AND subject = ?', [vp.email, `Updated for your review: ${fixTitle}`])), 'the approvers are told it replaces the earlier version');
  Users.setBoardRole(admin.id, 'president');
  fp = await req(`/members/documents/${fix.id}`);
  r = await req(`/members/documents/${fix.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(fp.text), version: '1', decision: 'approved' } });
  record(Docs_status(fix.id) === 'in_review' && !get('SELECT 1 AS x FROM document_reviews r JOIN document_versions v ON v.id = r.version_id WHERE v.document_id = ?', [fix.id]), 'the replaced version can no longer be approved');
  record(fp.text.includes('Replaced before a decision') && fp.text.includes('Takes the place of version 1, which had not been decided.'), 'the page labels the replaced version and the history records the swap');
  Users.setBoardRole(admin.id, 'secretary');
  fp = await req(`/members/documents/${fix.id}`);
  r = await req(`/members/documents/${fix.id}/withdraw`, { method: 'POST', body: { _csrf: csrfFrom(fp.text) } });
  fp = await req(`/members/documents/${fix.id}`);
  record(Docs_status(fix.id) === 'draft' && /withdrew version 2 from review/.test(fp.text) && fp.text.includes('Send version 2 for review'), 'withdrawing takes it out of review, back to a draft that can be sent again');
  r = await req(`/members/documents/${fix.id}/withdraw`, { method: 'POST', body: { _csrf: csrfFrom(fp.text) } });
  record(Docs_status(fix.id) === 'draft', 'a draft cannot be withdrawn again');
  Users.setBoardRole(admin.id, null);
  r = await req(`/members/documents/${fix.id}/withdraw`, { method: 'POST', body: { _csrf: csrfFrom(fp.text) } });
  record(r.status === 403, 'only an officer can withdraw', `-> ${r.status}`);
  Users.setBoardRole(admin.id, 'secretary');
  for (const v of all('SELECT stored_name FROM document_versions WHERE document_id = ?', [fix.id])) fs.rmSync(documentPath(v.stored_name), { force: true });
  run('DELETE FROM documents WHERE id = ?', [fix.id]);

  // The President approves (Vice President would do equally well).
  Users.setBoardRole(admin.id, 'president');
  const rp = await req(`/members/documents/${doc.id}`);
  r = await req(`/members/documents/${doc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(rp.text), version: '1', decision: 'changes_requested' } });
  record(Docs_status(doc.id) === 'in_review', 'asking for changes needs a comment');
  r = await req(`/members/documents/${doc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(rp.text), version: '7', decision: 'approved' } });
  record(Docs_status(doc.id) === 'in_review', 'a decision on a version that is not the current one is refused');
  r = await req(`/members/documents/${doc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(rp.text), version: '1', decision: 'approved', comment: 'ok' } });
  const rev = get('SELECT * FROM document_reviews WHERE version_id = ?', [v1.id]);
  record(Docs_status(doc.id) === 'approved' && rev?.reviewer_office === 'president' && rev.decision === 'approved', 'the President approves; the review records the office');
  r = await req(`/members/documents/${doc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(rp.text), version: '1', decision: 'changes_requested', comment: 'x' } });
  record(Docs_status(doc.id) === 'approved', 'an approved document cannot be reviewed again');

  // Approved but not yet published is called out, on the document and in the list.
  const approvedPage = await req(`/members/documents/${doc.id}`);
  record(/Approved · not published/.test(approvedPage.text), 'the document page flags approved but not published');
  r = await boardPage();
  record(/Approved · not published/.test(r.text), 'so does the board list');
  record(/History/.test(approvedPage.text) && /approved version 1/.test(approvedPage.text) && /sent version 1 for review/.test(approvedPage.text), 'the history lists who sent and approved it');

  // Publishing.
  r = await req(`/members/documents/${doc.id}/publish`, { method: 'POST', body: { _csrf: csrfFrom(rp.text) } });
  record(get('SELECT visibility FROM documents WHERE id = ?', [doc.id]).visibility === 'members', 'approved documents can be published');
  const after = await req(`/members/documents/${doc.id}`);
  record(!after.text.includes('/publish') && after.text.includes('/unpublish'), 'once published, the page offers Take down and not Publish');
  record(!/not published/i.test(after.text) && /pill-green">Published</.test(after.text), 'and its status reads Published');
  Users.setBoardRole(admin.id, null);
  r = await req(`/members/documents/${doc.id}`);
  record(r.status === 200 && !r.text.includes('Versions') && !r.text.includes('SHA-256'), 'an administrator who is not an officer sees only the published page', `-> ${r.status}`);
  r = await req(`/members/documents/${doc.id}/versions/1/download`);
  record(r.status === 403, "and cannot use the board's version route", `-> ${r.status}`);
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  r = await req('/members/documents');
  record(r.text.includes(title), 'members see it in the archive');
  r = await req(`/members/documents/${doc.id}/download`);
  const body = Buffer.from(await r.res.arrayBuffer());
  const disp = r.res.headers.get('content-disposition') ?? '';
  record(r.status === 200 && /^attachment/.test(disp) && r.res.headers.get('x-content-type-options') === 'nosniff' && body.equals(goodPdf), 'members download the exact file, as an attachment', `-> ${r.status} ${disp}`);
  r = await req(`/members/documents/${doc.id}`);
  record(r.status === 200 && r.text.includes('Download') && !r.text.includes('Versions'), 'members get a simple page for a published document', `-> ${r.status}`);
  r = await req(`/members/documents/${doc.id}/versions/1/download`);
  record(r.status === 403, "members cannot use the board's version route", `-> ${r.status}`);
  run("UPDATE users SET role = ? WHERE id = ?", [oldRole, admin.id]);

  // Revisions leave the published version alone.
  Users.setBoardRole(admin.id, 'secretary');
  const sp = await req(`/members/documents/${doc.id}`);
  await multipart(`/members/documents/${doc.id}/versions`, { _csrf: csrfFrom(sp.text), file: upload('v2.pdf', pdf(`v2 ${stamp}`)), note: 'typo' });
  const d2 = get('SELECT * FROM documents WHERE id = ?', [doc.id]);
  record(Docs_status(doc.id) === 'draft' && d2.published_version_id === v1.id, 'a revision is a new draft; the published version is unchanged');
  // Deleting versions, and the history that records it.
  const delPath = (n) => `/members/documents/${doc.id}/versions/${n}/delete`;
  const versionCount = () => get('SELECT COUNT(*) AS n FROM document_versions WHERE document_id = ?', [doc.id]).n;
  const v2row = get('SELECT * FROM document_versions WHERE document_id = ? AND number = 2', [doc.id]);
  const dp = await req(`/members/documents/${doc.id}`);
  record(!dp.text.includes(delPath(1)) && dp.text.includes(delPath(2)), 'Delete is offered for the draft but not for the published version');
  r = await req(delPath(1), { method: 'POST', body: { _csrf: csrfFrom(dp.text) } });
  record(versionCount() === 2, 'the published version cannot be deleted', `-> ${r.status}`);
  r = await req(delPath(2), { method: 'POST', body: { _csrf: csrfFrom(dp.text) } });
  record(versionCount() === 1 && !fs.existsSync(documentPath(v2row.stored_name)), 'a draft version can be deleted, file and all');
  record(Docs_status(doc.id) === 'approved', 'deleting the newest version puts the document back to what the one before was');
  const hist = await req(`/members/documents/${doc.id}`);
  record(/deleted version 2/.test(hist.text) && hist.text.includes(v2row.sha256.slice(0, 16)), 'the history shows the deletion, with the file name and fingerprint');
  await multipart(`/members/documents/${doc.id}/versions`, { _csrf: csrfFrom(hist.text), file: upload('v3.pdf', pdf(`v3 ${stamp}`)) });
  record(Boolean(get('SELECT 1 AS x FROM document_versions WHERE document_id = ? AND number = 3', [doc.id])) && !get('SELECT 1 AS x FROM document_versions WHERE document_id = ? AND number = 2', [doc.id]), 'version numbers are not reused');

  Users.setBoardRole(admin.id, 'treasurer');
  const tp = await req(`/members/documents/${doc.id}`);
  r = await req(`/members/documents/${doc.id}/unpublish`, { method: 'POST', body: { _csrf: csrfFrom(tp.text) } });
  record(r.status === 403 && get('SELECT visibility FROM documents WHERE id = ?', [doc.id]).visibility === 'members', 'the treasurer cannot take a document down', `-> ${r.status}`);
  Users.setBoardRole(admin.id, 'secretary');
  r = await req(`/members/documents/${doc.id}/unpublish`, { method: 'POST', body: { _csrf: csrfFrom(tp.text) } });
  record(get('SELECT visibility FROM documents WHERE id = ?', [doc.id]).visibility === 'board', 'the secretary can take it down');
  const ap = await req(`/members/documents/${doc.id}`);
  r = await req(delPath(1), { method: 'POST', body: { _csrf: csrfFrom(ap.text) } });
  record(versionCount() === 2 && !ap.text.includes(delPath(1)), 'the secretary cannot delete an approved version');
  Users.setBoardRole(admin.id, 'president');
  const pp = await req(`/members/documents/${doc.id}`);
  r = await req(delPath(1), { method: 'POST', body: { _csrf: csrfFrom(pp.text) } });
  record(versionCount() === 1, 'the President can');
  r = await req(delPath(3), { method: 'POST', body: { _csrf: csrfFrom(pp.text) } });
  record(versionCount() === 1, 'the only remaining version cannot be deleted');

  // Clean up everything this block made.
  for (const v of all('SELECT stored_name FROM document_versions WHERE document_id = ?', [doc.id])) fs.rmSync(documentPath(v.stored_name), { force: true });
  run('DELETE FROM documents WHERE id = ?', [doc.id]);
  run('DELETE FROM email_outbox WHERE to_addr = ?', [vp.email]);
  run('DELETE FROM users WHERE id = ?', [vp.id]);
  Users.setBoardRole(admin.id, oldOffice);
  run('UPDATE users SET role = ? WHERE id = ?', [oldRole, admin.id]);
  for (const u of [heldPres, heldVp]) if (u && !Users.findById(u.id).board_role) Users.setBoardRole(u.id, u.board_role);
}

function Docs_status(id) {
  return get('SELECT status FROM documents WHERE id = ?', [id])?.status;
}

console.log('\nScheduled emails and unsubscribe');
{
  // The mailer echoes every queued message to the console in development; with a
  // whole membership per reminder that would bury the results, so hide just those.
  const realLog = console.log;
  console.log = (...args) => {
    const first = String(args[0] ?? '');
    if (first.includes('outbox #') || first.startsWith('[scheduler]')) return;
    realLog(...args);
  };
  const stamp = Date.now();
  const title = `Smoke Meeting ${stamp}`;
  const oldOffice = Users.findById(admin.id).board_role;
  const heldTreasurer = Users.listBoard().find((u) => u.board_role === 'treasurer');
  const wasPaused = Scheduler.isPaused();
  const mk = (tag, extra = '') => {
    const u = Users.createUser({ email: `smoke.sched.${tag}.${stamp}@example.com`, firstName: tag, lastName: 'Sched', role: 'member', status: 'active' });
    if (extra) run(extra, [u.id]);
    return u;
  };
  const a = mk('A');
  const b = mk('B', 'UPDATE users SET mail_reminders = 0 WHERE id = ?');
  const c = mk('C', "UPDATE users SET status = 'suspended' WHERE id = ?");
  const addEvent = (label, startsAt) =>
    Number(run(
      `INSERT INTO events (slug, title, starts_at, kind, status, created_at, updated_at)
       VALUES (?, ?, ?, 'meeting', 'published', ?, ?)`,
      [`smoke-meeting-${label}-${stamp}`, `${title} ${label}`, startsAt.toISOString(), new Date().toISOString(), new Date().toISOString()]
    ).lastInsertRowid);
  const mailTo = (u, like) => get('SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [u.email, `%${like}%`]).n;
  const evt = (id) => get('SELECT * FROM events WHERE id = ?', [id]);

  // Administrators only: an officer who is not an admin cannot see it.
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  Users.setBoardRole(admin.id, 'treasurer');
  let r = await req('/members/admin/schedule');
  record(r.status === 403, 'an officer who is not an administrator cannot open Scheduled emails', `-> ${r.status}`);
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
  Users.setBoardRole(admin.id, null);
  r = await req('/members/admin/schedule');
  record(r.status === 200 && /Scheduled emails/.test(r.text), 'an administrator can, without holding an office');
  r = await req('/members');
  record(/href="[^"]*\/members\/admin\/schedule"/.test(r.text), 'the admin menu has an Automation tab');

  // The day-before reminder.
  const e1 = addEvent('one', zonedToUtc(2031, 3, 13, 19, 0));
  const due1 = Scheduler.reminderDueAt(evt(e1));
  record(toLocalInput(due1) === '2031-03-12T09:00', 'the reminder is due at 9:00 the morning before, chapter time', toLocalInput(due1));
  const early = new Date(due1.getTime() - 3600_000);
  let t = await Scheduler.tick({ now: early });
  record(!t.sent.length && mailTo(a, `${title} one`) === 0, 'nothing goes out before it is due');
  const at1 = new Date(due1.getTime() + 3600_000);
  t = await Scheduler.tick({ now: at1 });
  record(t.sent.some((x) => x.key.startsWith(`event:${e1}:`)), 'it goes out once it is due');
  record(mailTo(a, `${title} one`) === 1, 'an opted-in member gets it');
  record(mailTo(b, `${title} one`) === 0, 'a member who turned reminders off does not');
  record(mailTo(c, `${title} one`) === 0, 'a suspended member does not');
  const row = get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [a.email, `%${title} one%`]);
  record(/\/unsubscribe\/[\w-]+\.[\w-]+/.test(row.body_text) && /List-Unsubscribe-Post/.test(row.headers ?? '') && /One-Click/.test(row.headers), 'it carries an unsubscribe link and the one-click header');
  record(/Thursday, March 13 at 7:00 PM/.test(row.body_text), 'the time reads in chapter time');
  record(/<table/.test(row.body_html ?? '') && row.body_html.includes(`${title} one`) && /\/unsubscribe\/[\w-]+\.[\w-]+/.test(row.body_html) && /Thursday, March 13 at 7:00 PM/.test(row.body_html), 'it also has a styled HTML version, with the details and unsubscribe link');
  const hostile = eventReminderEmail({
    name: '<b>N</b>', title: '<img src=x onerror=alert(1)> & Co', when: { long: 'Thursday', short: 'Thu' }, where: '<script>x</script>',
    summary: '"><svg onload=1>', rainDate: '<i>', link: 'https://x.test/?a=1&b="2"', unsubscribeLink: 'https://x.test/u', accountLink: 'https://x.test/a',
  });
  // The badge travels inside the message: no remote image, and it survives real MIME building.
  const parts = inlineAttachments(row.body_html);
  const built = await nodemailer.createTransport({ streamTransport: true, buffer: true }).sendMail({
    from: 'a@example.com', to: 'b@example.com', subject: 's', text: row.body_text, html: row.body_html, attachments: parts,
  });
  const mime = built.message.toString();
  record(!/<img[^>]+src="https?:/.test(row.body_html) && parts.length === 1 && fs.statSync(parts[0].path).size < 20_000 && /Content-ID: <eaa-logo>/i.test(mime) && /multipart\/related/.test(mime) && /<img[^>]+src="cid:eaa-logo"/.test(mime.replace(/=\r?\n/g, '').replace(/=3D/g, '=')), 'the badge is attached to the message itself (cid), not fetched from a website');
  record(!/<img src=x|<script|<svg|<b>N|<i>/.test(hostile.html) && hostile.html.includes('&lt;img src=x') && !hostile.html.includes('href="https://x.test/?a=1&b="'), 'markup in an event title or location cannot get into the HTML email');
  t = await Scheduler.tick({ now: at1 });
  record(!t.sent.length && mailTo(a, `${title} one`) === 1, 'a second run sends nothing more (no repeats)');

  // A meeting that moves gets a fresh reminder for its new date.
  run('UPDATE events SET starts_at = ? WHERE id = ?', [zonedToUtc(2031, 3, 20, 19, 0).toISOString(), e1]);
  t = await Scheduler.tick({ now: new Date(Scheduler.reminderDueAt(evt(e1)).getTime() + 3600_000) });
  record(t.sent.length === 1 && mailTo(a, `${title} one`) === 2, 'a moved meeting gets a new reminder for its new date');

  // Too late to be useful.
  const e2 = addEvent('two', zonedToUtc(2031, 4, 10, 19, 0));
  t = await Scheduler.tick({ now: new Date(Scheduler.reminderDueAt(evt(e2)).getTime() + 20 * 3600_000) });
  record(t.skipped.length === 1 && mailTo(a, `${title} two`) === 0, 'a reminder more than 18 hours late is skipped, not sent');

  // Unsubscribe. The links are signed with SESSION_SECRET, which a development server
  // makes up afresh at every start, so these checks only work when this script and the
  // server share one (SESSION_SECRET=... for both). Otherwise say so rather than fail.
  const tok = makeToken(a.id, 'reminders');
  const shared = (await fetch(`${BASE}/unsubscribe/${tok}`)).status === 200;
  if (!shared) {
    realLog('  skip unsubscribe link checks: the server signs with a different SESSION_SECRET than this script (set the same one for both to run them)');
  } else {
    r = await req(`/unsubscribe/${tok}`);
    record(r.status === 200 && /Unsubscribe/.test(r.text) && Users.findById(a.id).mail_reminders === 1, 'the link asks first; opening it changes nothing');
    r = await req(`/unsubscribe/${tok}`, { method: 'POST', body: {} });
    record(r.status === 200 && Users.findById(a.id).mail_reminders === 0 && Users.findById(a.id).mail_newsletter === 1, 'confirming turns off that one category only');
    r = await req(`/unsubscribe/${tok}/resubscribe`, { method: 'POST', body: {} });
    record(Users.findById(a.id).mail_reminders === 1, 'and it can be turned back on');
    const oneClick = await fetch(`${BASE}/unsubscribe/${tok}`, {
      method: 'POST',
      headers: { 'content-type': 'application/x-www-form-urlencoded' },
      body: 'List-Unsubscribe=One-Click',
    });
    record(oneClick.status === 200 && Users.findById(a.id).mail_reminders === 0, "a mail client's one-click button works with no login or form token", `-> ${oneClick.status}`);
    const bad = await fetch(`${BASE}/unsubscribe/${tok.slice(0, -2)}xx`, { method: 'POST' });
    await fetch(`${BASE}/unsubscribe/${makeToken(b.id, 'newsletter')}`, { method: 'POST' });
    record(bad.status === 404 && Users.findById(b.id).mail_newsletter === 0 && Users.findById(b.id).mail_meeting_notices === 1, 'a forged link does nothing; a real one affects only its own category');
    const ghost = await fetch(`${BASE}/unsubscribe/${makeToken(999999, 'reminders')}`, { method: 'POST' });
    record(ghost.status === 404, 'a link for nobody is refused');
  }
  run('UPDATE users SET mail_reminders = 0 WHERE id = ?', [a.id]); // opted out, whichever way

  // Pause, and the officers' page.
  const e3 = addEvent('three', zonedToUtc(2031, 5, 8, 19, 0));
  const at3 = new Date(Scheduler.reminderDueAt(evt(e3)).getTime() + 3600_000);
  Scheduler.setPaused(true);
  t = await Scheduler.tick({ now: at3 });
  record(t.paused && !t.sent.length && !get('SELECT 1 AS x FROM scheduled_sends WHERE occurrence_key LIKE ?', [`event:${e3}:%`]), 'while paused nothing is sent or recorded');
  Scheduler.setPaused(false);
  t = await Scheduler.tick({ now: at3 });
  const someoneElse = Users.listMembers({ status: 'active' }).find((m) => m.id !== a.id && m.id !== b.id && !m.email.startsWith('smoke.'));
  record(t.sent.length === 1 && mailTo(a, `${title} three`) === 0 && mailTo(someoneElse, `${title} three`) === 1, 'resumed, it sends, and still leaves out the member who opted out');

  const near = addEvent('near', new Date(Date.now() + 10 * 86_400_000));
  const nearKey = Scheduler.plan().find((p) => p.event.id === near)?.key;
  let page = await req('/members/admin/schedule');
  record(Boolean(nearKey) && page.text.includes(`${title} near`) && /Scheduled/.test(page.text), 'the page lists an upcoming reminder');
  r = await req('/members/admin/schedule/skip', { method: 'POST', body: { _csrf: csrfFrom(page.text), key: nearKey } });
  record(Scheduler.plan().find((p) => p.key === nearKey)?.state === 'skipped', 'an officer can skip it');
  r = await Scheduler.tick({ now: new Date(Scheduler.reminderDueAt(evt(near)).getTime() + 3600_000) });
  record(mailTo(a, `${title} near`) === 0, 'a skipped reminder is not sent');
  page = await req('/members/admin/schedule');
  r = await req('/members/admin/schedule/skip', { method: 'POST', body: { _csrf: csrfFrom(page.text), key: nearKey, undo: '1' } });
  record(Scheduler.plan().find((p) => p.key === nearKey)?.state === 'scheduled', 'and restored');
  r = await req('/members/admin/schedule/test', { method: 'POST', body: { _csrf: csrfFrom(page.text), key: nearKey } });
  record(mailTo(admin, '[TEST]') >= 1, 'an officer can email themselves a test copy');
  r = await req('/members/admin/schedule/pause', { method: 'POST', body: { _csrf: csrfFrom(page.text), paused: '1' } });
  record(Scheduler.isPaused(), 'the page can pause sending');
  Scheduler.setPaused(false);

  // Clean up.
  for (const id of [e1, e2, e3, near]) {
    run('DELETE FROM notices WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM scheduled_sends WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM events WHERE id = ?', [id]);
  }
  run('DELETE FROM email_outbox WHERE subject LIKE ?', [`%${title}%`]);
  run("DELETE FROM email_outbox WHERE to_addr = ? AND subject LIKE '[TEST]%'", [admin.email]);
  for (const u of [a, b, c]) {
    run('DELETE FROM email_outbox WHERE to_addr = ?', [u.email]);
    run('DELETE FROM users WHERE id = ?', [u.id]);
  }
  Scheduler.setPaused(wasPaused);
  console.log = realLog;
  Users.setBoardRole(admin.id, oldOffice);
  if (heldTreasurer && !Users.findById(heldTreasurer.id).board_role) Users.setBoardRole(heldTreasurer.id, 'treasurer');
}

console.log('\nMeeting notices');
{
  const realLog = console.log;
  console.log = (...args) => {
    const first = String(args[0] ?? '');
    if (first.includes('outbox #') || first.startsWith('[scheduler]') || first.startsWith('[notices]')) return;
    realLog(...args);
  };
  const stamp = Date.now();
  const title = `Smoke Notice ${stamp}`;
  const oldOffice = Users.findById(admin.id).board_role;
  const heldPres = Users.listBoard().find((u) => u.board_role === 'president');
  const heldVp = Users.listBoard().find((u) => u.board_role === 'vice_president');
  const heldSec = Users.listBoard().find((u) => u.board_role === 'secretary');
  const wasPaused = Scheduler.isPaused();
  const mk = (tag, extra = '') => {
    const u = Users.createUser({ email: `smoke.notice.${tag}.${stamp}@example.com`, firstName: tag, lastName: 'Notice', role: 'member', status: 'active' });
    if (extra) run(extra, [u.id]);
    return u;
  };
  const vp = mk('VP');
  const ma = mk('A');
  const mb = mk('B', 'UPDATE users SET mail_meeting_notices = 0 WHERE id = ?');
  Users.setBoardRole(vp.id, 'vice_president');
  Users.setBoardRole(admin.id, null);
  const addEvent = (label, startsAt) =>
    Number(run(
      `INSERT INTO events (slug, title, starts_at, kind, status, location_name, city, state, created_at, updated_at)
       VALUES (?, ?, ?, 'meeting', 'published', 'Hangar 2', 'Selkirk', 'NY', ?, ?)`,
      [`smoke-notice-${label}-${stamp}`, `${title} ${label}`, startsAt.toISOString(), new Date().toISOString(), new Date().toISOString()]
    ).lastInsertRowid);
  const noticeFor = (eventId) => get('SELECT * FROM notices WHERE event_id = ? ORDER BY id DESC', [eventId]);
  const mailTo = (u, like) => get('SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [u.email, `%${like}%`]).n;
  const days = (d, from) => new Date(from.getTime() + d * 86_400_000);
  const ids = [];
  const run_ = (now) => Notices.runNotices({ now });

  // Drafting, about two weeks out.
  const start1 = zonedToUtc(2031, 6, 12, 19, 0);
  const e1 = addEvent('one', start1); ids.push(e1);
  await run_(days(-15, start1));
  record(!noticeFor(e1), 'no notice is drafted more than two weeks before a meeting');
  await run_(days(-13, start1));
  const n1 = noticeFor(e1);
  record(n1?.status === 'draft', 'a draft is made about two weeks out');
  record(toLocalInput(n1.send_at) === '2031-06-02T09:00', 'it is due ten days before, at 9:00 chapter time', toLocalInput(n1?.send_at));
  record(mailTo(vp, 'Meeting notice to approve') === 1, 'the Vice President is told it is ready');
  await run_(days(-13, start1));
  record(mailTo(vp, 'Meeting notice to approve') === 1 && get('SELECT COUNT(*) AS n FROM notices WHERE event_id = ?', [e1]).n === 1, 'running again makes no second draft or email');

  // Unapproved: chased daily, never sent.
  const due1 = new Date(n1.send_at);
  await run_(new Date(due1.getTime() + 3600_000));
  record(mailTo(vp, 'Still waiting for approval') === 1, 'when due and unapproved, the approvers are chased');
  await run_(new Date(due1.getTime() + 2 * 3600_000));
  record(mailTo(vp, 'Still waiting for approval') === 1, 'but only once a day');
  await run_(new Date(due1.getTime() + 26 * 3600_000));
  record(mailTo(vp, 'Still waiting for approval') === 2, 'and again the next day');
  record(mailTo(ma, `${title} one`) === 0 && noticeFor(e1).status === 'draft', 'an unapproved notice is never sent');

  // Who can do what.
  Users.setBoardRole(admin.id, 'secretary');
  let page = await req(`/members/documents/notices/${n1.id}`);
  record(page.status === 200 && /Needs approval/.test(page.text) && page.text.includes('Approve this notice'), 'the secretary can open it and is offered Approve', `-> ${page.status}`);
  let r = await req(`/members/documents/notices/${n1.id}`, { method: 'POST', body: { _csrf: csrfFrom(page.text), subject: 'Ready for the board', speaker: 'Pat Pilot: owning a Cub', agenda: '- Treasurer report\n- Fly-out planning\n3. Raffle', note: 'First paragraph.\n\nSecond paragraph.' } });
  record(noticeFor(e1).speaker?.startsWith('Pat Pilot') && noticeFor(e1).subject === 'Ready for the board', 'any officer can write the wording');
  Users.setBoardRole(admin.id, 'treasurer');
  page = await req(`/members/documents/notices/${n1.id}`);
  r = await req(`/members/documents/notices/${n1.id}/approve`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(!page.text.includes('Approve this notice') && r.status === 403 && noticeFor(e1).status === 'draft', 'the treasurer cannot approve', `-> ${r.status}`);
  Users.setBoardRole(admin.id, null);
  r = await req(`/members/documents/notices/${n1.id}`);
  record(r.status === 403, 'an administrator who is not an officer cannot open it', `-> ${r.status}`);

  // Approval, and what withdraws it.
  Users.setBoardRole(admin.id, 'president');
  page = await req(`/members/documents/notices/${n1.id}`);
  record(page.text.includes('Approve this notice'), 'the President is offered Approve');
  await req(`/members/documents/notices/${n1.id}/approve`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(noticeFor(e1).status === 'approved' && /President/.test(noticeFor(e1).approved_label ?? ''), 'the President approves; the record keeps the name and office');
  page = await req(`/members/documents/notices/${n1.id}`);
  await req(`/members/documents/notices/${n1.id}`, { method: 'POST', body: { _csrf: csrfFrom(page.text), subject: 'Ready for the board', speaker: 'Pat Pilot: owning a Cub (changed)', agenda: '- Treasurer report', note: '' } });
  record(noticeFor(e1).status === 'draft' && !noticeFor(e1).approved_by, 'editing an approved notice withdraws the approval');
  page = await req(`/members/documents/notices/${n1.id}`);
  await req(`/members/documents/notices/${n1.id}/approve`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  run("UPDATE events SET location_name = 'Hangar 3' WHERE id = ?", [e1]);
  const heads = mailTo(vp, 'Approval withdrawn');
  await run_(new Date(due1.getTime() + 3600_000));
  record(noticeFor(e1).status === 'draft' && mailTo(vp, 'Approval withdrawn') === heads + 1 && mailTo(ma, `${title} one`) === 0, 'changing the place after approval withdraws it, tells the approvers and sends nothing');
  page = await req(`/members/documents/notices/${n1.id}`);
  await req(`/members/documents/notices/${n1.id}/approve`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(noticeFor(e1).status === 'approved', 'it can be approved again');

  // Sending.
  const sendAt = new Date(noticeFor(e1).send_at);
  await run_(new Date(sendAt.getTime() - 3600_000));
  record(mailTo(ma, `${title} one`) === 0, 'an approved notice waits for its time');
  await run_(new Date(sendAt.getTime() + 3600_000));
  const sent = noticeFor(e1);
  record(sent.status === 'sent' && mailTo(ma, 'Meeting notice:') === 1, 'at its time an approved notice goes to members');
  record(mailTo(mb, 'Meeting notice:') === 0, 'a member who turned meeting notices off does not get it');
  const mail = get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [ma.email, '%Meeting notice:%']);
  record(/Pat Pilot/.test(mail.body_text) && /Treasurer report/.test(mail.body_html) && /Hangar 3/.test(mail.body_text) && /\/unsubscribe\//.test(mail.body_html) && /List-Unsubscribe/.test(mail.headers ?? ''), 'it carries the speaker, agenda, new place and an unsubscribe link');
  const post = sent.post_id && get('SELECT * FROM posts WHERE id = ?', [sent.post_id]);
  record(post?.status === 'published' && /Treasurer report/.test(post.body_md), 'it is also posted on the website');
  await run_(new Date(sendAt.getTime() + 7200_000));
  record(mailTo(ma, 'Meeting notice:') === 1, 'it is never sent twice');

  // Approved late: goes at the next run.
  const start2 = zonedToUtc(2031, 7, 10, 19, 0);
  const e2 = addEvent('two', start2); ids.push(e2);
  await run_(days(-13, start2));
  const n2 = noticeFor(e2);
  const late = new Date(new Date(n2.send_at).getTime() + 30 * 3600_000);
  Notices.approve(n2.id, Users.findById(admin.id), { now: late });
  await run_(late);
  record(noticeFor(e2).status === 'sent', 'approved after its time, it goes at the next run');

  // Too close to the meeting.
  const start3 = zonedToUtc(2031, 8, 14, 19, 0);
  const e3 = addEvent('three', start3); ids.push(e3);
  await run_(days(-13, start3));
  const n3 = noticeFor(e3);
  const closing = new Date(start3.getTime() - 47 * 3600_000);
  const refused = Notices.approve(n3.id, Users.findById(admin.id), { now: closing });
  await run_(closing);
  record(!refused.ok && noticeFor(e3).status === 'cancelled' && mailTo(ma, `${title} three`) === 0 && mailTo(vp, 'No meeting notice sent') >= 1, 'inside the last 48 hours nothing is sent; the approvers are told');

  // A meeting that moves.
  const start4 = zonedToUtc(2031, 9, 11, 19, 0);
  const e4 = addEvent('four', start4); ids.push(e4);
  await run_(days(-13, start4));
  const n4 = noticeFor(e4);
  Notices.approve(n4.id, Users.findById(admin.id), { now: days(-12, start4) });
  run('UPDATE events SET starts_at = ? WHERE id = ?', [zonedToUtc(2031, 9, 18, 19, 0).toISOString(), e4]);
  await run_(days(-5, start4));
  const old4 = get('SELECT * FROM notices WHERE id = ?', [n4.id]);
  const fresh4 = noticeFor(e4);
  record(old4.status === 'cancelled' && fresh4.id !== n4.id && fresh4.status === 'draft', 'a meeting that moves loses its approval and gets a new draft');
  record(mailTo(ma, `${title} four`) === 0, 'and the old approval sends nothing');
  // The Secretary can approve a notice too.
  Users.setBoardRole(admin.id, 'secretary');
  page = await req(`/members/documents/notices/${fresh4.id}`);
  await req(`/members/documents/notices/${fresh4.id}/approve`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(noticeFor(e4).status === 'approved' && /Secretary/.test(noticeFor(e4).approved_label ?? ''), 'the Secretary can approve a notice; the record keeps the office');
  record(Users.listBoard().filter((u) => Users.canApproveNotice(u)).some((u) => u.id === admin.id), 'and is among those told when one needs approving');

  // The pages, the badge, and pause.
  page = await req('/members/documents/board');
  record(/Meeting notices/.test(page.text) && page.text.includes(`${title} four`), 'the board page lists the notices');
  const e5 = addEvent('five', zonedToUtc(2031, 10, 9, 19, 0)); ids.push(e5);
  Scheduler.setPaused(true);
  await Scheduler.tick({ now: days(-13, zonedToUtc(2031, 10, 9, 19, 0)) });
  record(!noticeFor(e5), 'while paused no notice is drafted');
  Scheduler.setPaused(false);
  await Scheduler.tick({ now: days(-13, zonedToUtc(2031, 10, 9, 19, 0)) });
  record(Boolean(noticeFor(e5)), 'the scheduler tick also runs the notices');
  r = await req('/members/documents/notices/' + noticeFor(e5).id + '/preview', { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(mailTo(admin, '[PREVIEW]') >= 1, 'an officer can email themselves a preview');

  // Nothing a person types can inject markup.
  const hostile = meetingNoticeEmail({
    name: '<b>N</b>', title: '<img src=x onerror=1>', when: { long: 'Thu', short: 'Thu' }, where: '<script>x</script>',
    speaker: '<svg onload=1>', agenda: '<i>one</i>\n- "><u>two', note: '<a href=javascript:1>hi</a>', rainDate: '<s>', link: 'https://x.test/e', unsubscribeLink: 'https://x.test/u', accountLink: 'https://x.test/a',
  });
  record(!/<img src=x|<script|<svg|<b>N|<i>one|<u>two|<s>|<a href=javascript/.test(hostile.html), 'markup in a notice cannot get into the HTML email');

  // Clean up.
  for (const id of ids) {
    run('DELETE FROM notices WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM scheduled_sends WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM events WHERE id = ?', [id]);
  }
  run("DELETE FROM posts WHERE title LIKE ?", [`${title}%`]);
  run('DELETE FROM email_outbox WHERE subject LIKE ?', [`%${title}%`]);
  run("DELETE FROM email_outbox WHERE to_addr = ? AND subject LIKE '[PREVIEW]%'", [admin.email]);
  for (const u of [vp, ma, mb]) {
    run('DELETE FROM email_outbox WHERE to_addr = ?', [u.email]);
    run('DELETE FROM users WHERE id = ?', [u.id]);
  }
  Scheduler.setPaused(wasPaused);
  console.log = realLog;
  Users.setBoardRole(admin.id, oldOffice);
  for (const [u, office] of [[heldPres, 'president'], [heldVp, 'vice_president'], [heldSec, 'secretary']]) {
    if (u && !Users.findById(u.id).board_role && Users.findById(u.id)) Users.setBoardRole(u.id, office);
  }
}

console.log('\nMonthly newsletter');
{
  const realLog = console.log;
  console.log = (...args) => {
    if (/outbox #|^\[(scheduler|notices|newsletter)\]/.test(String(args[0] ?? '').trim())) return;
    realLog(...args);
  };
  const stamp = Date.now();
  const oldOffice = Users.findById(admin.id).board_role;
  const heldPres = Users.listBoard().find((u) => u.board_role === 'president');
  const wasPaused = Scheduler.isPaused();
  const mk = (tag, extra = '') => {
    const u = Users.createUser({ email: `smoke.news.${tag}.${stamp}@example.com`, firstName: tag, lastName: 'News', role: 'member', status: 'active' });
    if (extra) run(extra, [u.id]);
    return u;
  };
  const pres = mk('Pres');
  const ma = mk('A');
  const mb = mk('B', 'UPDATE users SET mail_newsletter = 0 WHERE id = ?');
  const mc = mk('C', "UPDATE users SET status = 'suspended' WHERE id = ?");
  Users.setBoardRole(pres.id, 'president');
  Users.setBoardRole(admin.id, null);
  const clearFuture = () => run("DELETE FROM newsletters WHERE month_key >= '2031'");
  clearFuture(); // earlier sections step the scheduler through 2031
  const mailTo = (u, like) => get('SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [u.email, `%${like}%`]).n;
  const mailOf = (u, like) => get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject LIKE ? ORDER BY id DESC', [u.email, `%${like}%`]);
  const at = (...a) => zonedToUtc(...a);
  const eventIds = [];
  const addEvent = (title, startsAt, status = 'published') => {
    const id = Number(run(
      `INSERT INTO events (slug, title, summary, starts_at, kind, status, location_name, created_at, updated_at) VALUES (?, ?, 'Coffee &amp; chat', ?, 'social', ?, 'Hangar 2', ?, ?)`,
      [`smoke-news-${eventIds.length}-${stamp}`, title, startsAt.toISOString(), status, new Date().toISOString(), new Date().toISOString()]
    ).lastInsertRowid);
    eventIds.push(id);
  };

  // When it is drafted, including short months, the year end and daylight saving.
  const due = (key) => toLocalInput(Newsletter.draftAtFor(key));
  record(due('2031-03') === '2031-02-28T21:00' && due('2032-03') === '2032-02-29T21:00' && due('2032-01') === '2031-12-31T21:00' && due('2031-04') === '2031-03-31T21:00', 'it is due at 9 PM on the last day of the month, chapter time');
  record(Newsletter.nextDraft({ now: at(2031, 1, 31, 20, 59) }).key === '2031-02' && Newsletter.nextDraft({ now: at(2031, 1, 31, 21, 0) }).key === '2031-03' && Newsletter.nextDraft({ now: at(2031, 12, 31, 22, 0) }).key === '2032-02', 'the Automation page knows which one is next');

  // What goes in it.
  addEvent(`News [One] *${stamp}*`, at(2031, 2, 1, 0, 0));
  addEvent(`News Two ${stamp}`, at(2031, 2, 28, 23, 30));
  addEvent(`News March ${stamp}`, at(2031, 3, 1, 0, 0));
  addEvent(`News Hidden ${stamp}`, at(2031, 2, 10, 19, 0), 'draft');
  const owner = ma.id;
  const buildId = Number(run("INSERT INTO builds (owner_id, slug, title, aircraft_type, visibility, tail_number, created_at, updated_at) VALUES (?, ?, ?, 'RV-7', 'members', 'N1699ZZ', '2030-01-01T00:00:00.000Z', '2030-01-01T00:00:00.000Z')", [owner, `smoke-news-build-${stamp}`, `News Build ${stamp}`]).lastInsertRowid);
  const addEntry = (title, when, status = 'published') => run('INSERT INTO build_updates (build_id, author_id, title, body_md, body_html, status, posted_at, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)', [buildId, owner, title, 'x', 'x', status, when, when, when]);
  addEntry('Left wing skinned', at(2031, 1, 15, 12).toISOString());
  addEntry('Secret draft entry', at(2031, 1, 16, 12).toISOString(), 'draft');
  addEntry('Ancient entry', at(2030, 11, 16, 12).toISOString());
  const addPost = (title, tags, status = 'published') => {
    const id = Posts.createPost({ title, summary: 'Short & sweet', bodyMd: 'Body', authorId: owner, status, tags });
    run('UPDATE posts SET published_at = ? WHERE id = ? AND published_at IS NOT NULL', [at(2031, 1, 20, 12).toISOString(), id]);
    return id;
  };
  const postIds = [addPost(`News Post ${stamp}`, []), addPost(`News Notice ${stamp}`, ['meeting-notice']), addPost(`News Unfinished ${stamp}`, [], 'draft')];
  run('UPDATE events SET latitude = 42.56, longitude = -73.83 WHERE id = ?', [eventIds[1]]);
  // New members: an approved request with a working account. Not imports, nor anyone yet to sign up.
  const join = (u, when) => run(
    `INSERT INTO membership_applications (first_name, last_name, email, message, status, reviewed_at, user_id, created_at) VALUES (?, 'News', ?, 'Hi', 'approved', ?, ?, '2020-01-01T00:00:00.000Z')`,
    [u.first_name, u.email, when.toISOString(), u.id]
  );
  const pending = mk('Notyet', "UPDATE users SET status = 'pending' WHERE id = ?");
  join(ma, at(2031, 1, 10, 12));
  join(pending, at(2031, 1, 11, 12));
  const flyIds = ['Pancakes', 'Hidden fly-out'].map((title, i) => Flyins.createEvent({ title: `${title} ${stamp}`, starts_at: at(2031, 2, 14, 9).toISOString(), ends_at: null, all_day: 0, airport: 'SCH', location: 'Schenectady, NY', url: null, details: null }, i ? mb : ma));
  Flyins.setHidden(flyIds[1], true);
  const toolIds = [['New reamer', at(2031, 1, 12, 12)], ['Old reamer', at(2030, 6, 1, 12)]].map(([name, when]) =>
    Number(run('INSERT INTO tools (owner_id, name, created_at, updated_at) VALUES (?, ?, ?, ?)', [owner, `${name} ${stamp}`, when.toISOString(), when.toISOString()]).lastInsertRowid));
  const siteUpdates = [
    { id: 't-old', date: '2030-06-01', title: 'Old thing', text: 'Long ago.' },
    { id: 't-new', date: '2031-01-31', title: 'Shiny thing', text: 'You can now shine.', path: '/events' },
  ];

  let r = await Newsletter.runNewsletter({ now: at(2031, 1, 31, 20, 55), siteUpdates });
  record(!Newsletter.getByMonth('2031-02'), 'nothing is drafted for February before its time');
  clearFuture();
  r = await Newsletter.runNewsletter({ now: at(2031, 1, 31, 21, 5), siteUpdates });
  let n = Newsletter.getByMonth('2031-02');
  record(r.drafted === n?.id && n.status === 'draft' && mailTo(pres, 'Newsletter to approve: February 2031') === 1, 'on the last night a draft is made and the President is told');
  await Newsletter.runNewsletter({ now: at(2031, 1, 31, 21, 10), siteUpdates });
  record(mailTo(pres, 'Newsletter to approve') === 1 && mailTo(ma, 'newsletter') === 0, 'running again makes nothing new, and members get nothing');
  record(n.coming_up.includes(`News \\[One\\] \\*${stamp}\\*`) && n.coming_up.includes(`News Two ${stamp}`) && !n.coming_up.includes('News March') && !n.coming_up.includes('News Hidden'), 'coming up: that month\'s published events, by chapter-time month');
  record(n.updates.includes('Left wing skinned') && !/Secret draft|Ancient|N1699ZZ/.test(n.updates), 'builds: entries since the last one; no drafts, old entries or registrations');
  record(n.updates.includes(`News Post ${stamp}`) && !/News Notice|News Unfinished/.test(n.updates), 'blog: published posts, without drafts or the site\'s own meeting notices');
  record(/Shiny thing/.test(n.website) && !/Old thing/.test(n.website), 'website: recent changes only');

  const entryId = get("SELECT id FROM build_updates WHERE build_id = ? AND title = 'Left wing skinned'", [buildId]).id;
  record(n.updates.includes(`/builds/smoke-news-build-${stamp}#entry-${entryId})`) && n.updates.includes(`/members/directory#member-${owner})`), 'log entries and member names link to their place on the site');
  record(n.coming_up.includes(`/events/smoke-news-1-${stamp}/directions)`) && !n.coming_up.includes(`/events/smoke-news-0-${stamp}/directions)`), 'events link to directions only when the place is on the map');
  const buildPage = await req(`/builds/smoke-news-build-${stamp}`);
  const dirPage = await req('/members/directory');
  record(buildPage.text.includes(`id="entry-${entryId}"`) && dirPage.text.includes(`id="member-${owner}"`), 'and those places exist on the pages');

  record(n.welcome.includes(`#member-${ma.id})`) && !/Notyet|B News|Pres/.test(n.welcome), 'welcome: people who joined through the website and have an account, nobody else');
  record(n.flyouts.includes(`Pancakes ${stamp}`) && /\/members\/flyins\/\d+\)/.test(n.flyouts) && /1 member would go/.test(n.flyouts) && !n.flyouts.includes('Hidden fly-out'), 'fly-outs: the month\'s, with how many would go; hidden ones left out');
  record(n.tools.includes(`New reamer ${stamp}`) && n.tools.includes(`/members/locker/${toolIds[0]})`) && !n.tools.includes('Old reamer'), 'Tool Locker: tools listed since the last one');
  // One reminder, the third morning.
  const nudges = () => mailTo(pres, 'Reminder: the February 2031 newsletter');
  await Newsletter.runNewsletter({ now: at(2031, 2, 3, 8, 55), siteUpdates });
  const before = nudges();
  await Newsletter.runNewsletter({ now: at(2031, 2, 3, 9, 5), siteUpdates });
  await Newsletter.runNewsletter({ now: at(2031, 2, 6, 9, 5), siteUpdates });
  record(before === 0 && nudges() === 1, 'an unapproved one brings the President one reminder, after three days, and only one');

  // Only the President and administrators; only the President approves.
  const path = `/members/newsletters/${n.id}`;
  const form = (page, extra = {}) => ({
    _csrf: csrfFrom(page.text), revision: page.text.match(/name="revision" value="(\d+)"/)?.[1], subject: n.subject, message: 'Hello from **Steve**.\n\n- [Events](/events)',
    ...Object.fromEntries(Newsletter.SECTIONS.map((s) => [s.column, n[s.column] ?? ''])), ...extra,
  });
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  Users.setBoardRole(admin.id, 'secretary');
  r = await req(path);
  record(r.status === 403, 'other officers cannot open it', `-> ${r.status}`);
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
  Users.setBoardRole(admin.id, null);
  let page = await req(path);
  record(page.status === 200 && !page.text.includes('value="approve"') && /president-signature\.png/.test(page.text), 'an administrator can open it, sees the signature, and is not offered Approve');
  r = await req(path, { method: 'POST', body: form(page, { then: 'approve' }) });
  record(r.status === 403 && Newsletter.getNewsletter(n.id).status === 'draft', 'and cannot approve it by hand-made request either', `-> ${r.status}`);
  page = await req('/members/admin/schedule');
  record(page.text.includes(path) && /Next draft/.test(page.text), 'it is listed on the Automation page');

  // The President, who need not be an administrator.
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  Users.setBoardRole(admin.id, 'president');
  record(todosFor(Users.findById(admin.id)).some((t) => t.href === path), "it is on the President's to-do list");
  page = await req(path);
  r = await req(path, { method: 'POST', body: form(page, { message: n.message, then: 'approve' }) });
  record(Newsletter.getNewsletter(n.id).status === 'draft' && mailTo(ma, 'newsletter') === 0, 'it cannot be approved with the placeholder still in it');
  page = await req(path);
  const stale = form(page, { message: 'Overwrites' });
  r = await req(path, { method: 'POST', body: form(page, { then: 'sample' }) });
  const sample = mailOf(Users.findById(admin.id), '[SAMPLE]');
  record(Newsletter.getNewsletter(n.id).message.startsWith('Hello from') && /Hello from <strong>Steve/.test(sample?.body_html ?? '') && mailTo(ma, 'newsletter') === 0, 'a sample saves first, and goes only to the person who asked');
  r = await req(path, { method: 'POST', body: stale });
  record(r.status === 409 && r.text.includes('Overwrites') && Newsletter.getNewsletter(n.id).message.startsWith('Hello from'), 'an out-of-date page cannot overwrite newer wording, and keeps what was typed', `-> ${r.status}`);

  // Approve and send: what was on the screen, to everyone who wants it, once.
  page = await req(path);
  r = await req(path, { method: 'POST', body: form(page, { message: 'Final words from **Steve**. [Events](/events)', website: '', then: 'approve' }) });
  n = Newsletter.getNewsletter(n.id);
  record(n.status === 'sent' && /President/.test(n.approved_label) && mailTo(ma, 'newsletter: February 2031') === 1, 'the President approves and it goes straight to members');
  record(mailTo(mb, 'newsletter') === 0 && mailTo(mc, 'newsletter') === 0 && n.recipients === Users.mailRecipients('mail_newsletter').length, 'not to members who switched it off, nor suspended ones');
  const mail = mailOf(ma, 'newsletter: February 2031');
  record(/Final words from <strong>Steve/.test(mail.body_html) && /Coming up in February/.test(mail.body_html) && !/New on the website/.test(mail.body_html + mail.body_text), 'it carries the last edits, and leaves out an empty section');
  record(mail.body_html.includes(`News [One] *${stamp}*`) && mail.body_text.includes(`News [One] *${stamp}*`) && !/\*\*|\\\[/.test(mail.body_text) && /Coffee (&amp;|&) chat/.test(mail.body_html) && /Coffee & chat/.test(mail.body_text), 'titles read as typed in both versions');
  record(new RegExp(`href="${config.site.baseUrl}[^"]*/events"`).test(mail.body_html) && /\/unsubscribe\//.test(mail.body_html) && /One-Click/.test(mail.headers ?? ''), 'links are complete addresses; it has the unsubscribe link and header');
  record(['/events', '/builds', '/members/blog', '/members/flyins', '/members/locker', '/members/directory'].every((l) => mail.body_html.includes(`${l}"`)) && /On the website:/.test(mail.body_text), 'it ends with links to the main parts of the site');
  const order = [mail.body_html.indexOf('Final words'), mail.body_html.indexOf('cid:president-signature'), mail.body_html.indexOf('>Welcome aboard</h2>'), mail.body_html.indexOf('>Coming up in February</h2>')];
  record(order.every((x, i) => x > (order[i - 1] ?? 0)) && mail.body_text.indexOf('\nSteve\n') < mail.body_text.indexOf('== Welcome'), 'the signature sits under the message, before the sections');
  const parts = inlineAttachments(mail.body_html);
  record(parts.length === 2 && parts.some((a) => a.cid === 'president-signature' && fs.existsSync(a.path)) && /alt="Steve"/.test(mail.body_html), "Steve's signature travels inside the message");
  await Newsletter.runNewsletter({ now: at(2031, 2, 2, 9, 0), siteUpdates });
  r = await req(path, { method: 'POST', body: form(page, { then: 'approve' }) });
  record(mailTo(ma, 'newsletter: February 2031') === 1, 'it is never sent twice');
  page = await req(path);
  record(page.status === 200 && page.text.includes('Final words from') && !page.text.includes('newsletter-form'), 'afterwards it can be read but not changed');

  // March: picks up from February; unsent ones give way and their news carries over.
  run("UPDATE newsletters SET website_ids = '[\"t-new\"]' WHERE id = ?", [n.id]);
  await Newsletter.runNewsletter({ now: at(2031, 2, 28, 21, 5), siteUpdates });
  const march = Newsletter.getByMonth('2031-03');
  record(['welcome', 'flyouts', 'updates', 'tools', 'website'].every((c) => march[c] === null) && Newsletter.sectionsOf(march).map((x) => x.heading).join() === 'Coming up in March', 'the next one repeats nothing, and sections with nothing new are not shown');
  run("UPDATE users SET status = 'active', password_set_at = ? WHERE id = ?", [at(2031, 3, 10, 12).toISOString(), pending.id]);
  run('UPDATE membership_applications SET reviewed_at = ? WHERE user_id = ?', [at(2031, 2, 20, 12).toISOString(), pending.id]);
  addEntry('Right wing skinned', at(2031, 3, 15, 12).toISOString());
  await Newsletter.runNewsletter({ now: at(2031, 3, 31, 21, 5), siteUpdates });
  const april = Newsletter.getByMonth('2031-04');
  record(Newsletter.getNewsletter(march.id).status === 'cancelled' && april.status === 'draft' && april.covers_from === march.covers_from, 'an unapproved one is set aside, and the next covers its news too');

  record(april.welcome?.includes('Notyet') && !april.welcome.includes(`#member-${ma.id})`), 'someone approved earlier is welcomed once they sign up; nobody is welcomed twice');
  record(april.updates.includes('Right wing') && !april.updates.includes('Left wing'), 'and only the new build entries are listed');

  // Pause, catching up, and missing the window.
  Scheduler.setPaused(true);
  page = await req(`/members/newsletters/${april.id}`);
  await req(`/members/newsletters/${april.id}`, { method: 'POST', body: form(page, { subject: `April ${stamp}`, message: '', then: 'approve' }) });
  record(Newsletter.getNewsletter(april.id).status === 'approved' && mailTo(ma, `April ${stamp}`) === 0, 'approved during a pause, it waits');
  await Scheduler.tick({ now: at(2031, 4, 30, 22, 0) });
  record(!Newsletter.getByMonth('2031-05') && mailTo(ma, `April ${stamp}`) === 0, 'while paused nothing is drafted or sent');
  Scheduler.setPaused(false);
  await Scheduler.tick({ now: at(2031, 5, 3, 9, 0) });
  record(!mailOf(ma, `April ${stamp}`)?.body_html.includes('president-signature'), 'with no message there is no signature');
  record(mailTo(ma, `April ${stamp}`) === 1 && Boolean(Newsletter.getByMonth('2031-05')), 'resumed, it goes out, and a missed draft is made a few days late');
  await Newsletter.runNewsletter({ now: at(2031, 6, 20, 9, 0), siteUpdates });
  record(!Newsletter.getByMonth('2031-06'), 'but not weeks late');

  // Deleting: for good, as far as the schedule is concerned, and never a sent one.
  await Newsletter.runNewsletter({ now: at(2031, 7, 31, 21, 5), siteUpdates });
  const quiet = Newsletter.getByMonth('2031-08');
  record(Newsletter.sectionsOf(quiet).length === 0, 'a month with nothing new has no sections at all, and no filler');
  // The very first newsletter looks back one month, not further.
  const sentOnes = all("SELECT id FROM newsletters WHERE status = 'sent'").map((x) => x.id);
  for (const id of sentOnes) run("UPDATE newsletters SET status = 'cancelled' WHERE id = ?", [id]);
  const first = await Newsletter.createDraft('2031-09', { now: at(2031, 8, 31, 21, 5), siteUpdates: [{ id: 'j', date: '2031-07-20', title: 'July thing', text: 'x' }, { id: 'a', date: '2031-08-20', title: 'August thing', text: 'x' }] });
  record(/August thing/.test(first.website) && !/July thing/.test(first.website), 'the first newsletter covers the month just ended and nothing older');
  Newsletter.remove(first.id);
  for (const id of sentOnes) run("UPDATE newsletters SET status = 'sent' WHERE id = ?", [id]);
  Newsletter.remove(quiet.id);
  await Newsletter.runNewsletter({ now: at(2031, 8, 1, 9, 0), siteUpdates });
  record(!Newsletter.getByMonth('2031-08') && Newsletter.runnable({ now: at(2031, 8, 1, 9, 0) }).key === '2031-08', 'a deleted draft is not made again by the schedule, but can be run by hand');
  record(!Newsletter.remove(april.id) && Newsletter.getNewsletter(april.id).status === 'sent', 'a sent newsletter cannot be deleted');
  record(Newsletter.runnable({ now: at(2031, 9, 30, 20, 0) }).key === '2031-09' && Newsletter.runnable({ now: at(2031, 9, 30, 21, 30) }).key === '2031-10', "next month's can be run once its time has come, not before");
  run("DELETE FROM app_state WHERE key LIKE 'newsletter_deleted:2031%'");

  // By hand, from the Automation page; refresh; skip; delete.
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
  const { key: thisMonth, existing: already } = Newsletter.runnable();
  if (!already) {
    page = await req('/members/admin/schedule');
    r = await req('/members/newsletters', { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
    const mine = Newsletter.getByMonth(thisMonth);
    record(mine?.status === 'draft', "an administrator can start this month's by hand");
    page = await req(`/members/newsletters/${mine.id}`);
    await req(`/members/newsletters/${mine.id}`, { method: 'POST', body: form(page, { message: 'Keep me', coming_up: 'Lose me' }) });
    page = await req(`/members/newsletters/${mine.id}`);
    await req(`/members/newsletters/${mine.id}/refresh`, { method: 'POST', body: { _csrf: csrfFrom(page.text), revision: form(page).revision } });
    const fresh = Newsletter.getNewsletter(mine.id);
    record(fresh.message === 'Keep me' && !fresh.coming_up.includes('Lose me'), 'the sections can be brought up to date without losing the message');
    await req(`/members/newsletters/${mine.id}/cancel`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
    record(Newsletter.getNewsletter(mine.id).status === 'cancelled', 'and a month can be skipped');
    page = await req('/members/admin/schedule');
    record(/<button[^>]*disabled[^>]*>Run the/.test(page.text) && page.text.includes(`/members/newsletters/${mine.id}/delete`), 'once it exists the Run button is off and Delete is offered');
    run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
    const del = { method: 'POST', body: { _csrf: csrfFrom(page.text) } };
    const refused = [(await req(`/members/newsletters/${mine.id}/delete`, del)).status, (await req('/members/newsletters', del)).status];
    run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
    record(refused.every((s) => s === 403) && Boolean(Newsletter.getNewsletter(mine.id)), 'running and deleting are for administrators, not the President', `-> ${refused}`);
    await req(`/members/newsletters/${mine.id}/delete`, del);
    page = await req('/members/admin/schedule');
    record(!Newsletter.getNewsletter(mine.id) && /<button type="submit" class="btn btn-primary btn-sm" *>Run the/.test(page.text), 'deleting removes it, and it can be run again');
    await req('/members/newsletters', del);
    const again = Newsletter.getByMonth(thisMonth);
    record(again?.status === 'draft' && again.id !== mine.id, 'running it again makes a fresh draft');
    run('DELETE FROM newsletters WHERE id = ?', [again.id]);
    run('DELETE FROM app_state WHERE key = ?', [`newsletter_deleted:${thisMonth}`]);
  }

  // Through the API, from the President's own AI assistant.
  if (!already) {
    run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]); // the signed-in account
    Users.setBoardRole(admin.id, null);
    const keysPath = '/members/admin/api-keys';
    const newKey = async (name, scope) => {
      const p = await req(keysPath);
      const made = await req(keysPath, { method: 'POST', body: { _csrf: csrfFrom(p.text), name: `${name} ${stamp}`, ...(scope ? { scope } : {}) } });
      return { status: made.status, key: made.text.match(/id="new-key"[^>]*value="(eaa1699_[A-Za-z0-9_-]+)"/)?.[1] };
    };
    const api = async (method, path, key, body, type = 'application/json') => {
      const res = await fetch(`${BASE}/api${path}`, {
        method,
        headers: { ...(key ? { authorization: `Bearer ${key}` } : {}), ...(body === undefined ? {} : { 'content-type': type }) },
        body: body === undefined ? undefined : typeof body === 'string' ? body : JSON.stringify(body),
      });
      return { status: res.status, json: await res.json().catch(() => null) };
    };
    const outbox = (like) => get('SELECT COUNT(*) AS n FROM email_outbox WHERE subject LIKE ?', [like]).n;
    const SENT = 'EAA Chapter 1699 newsletter:%';
    const SAMPLE = '[SAMPLE]%';
    const current = () => Newsletter.getByMonth(thisMonth);

    const otherKey = ApiKeys.createKey(`Smoke news fly-ins ${stamp}`, pres); // no purpose given: fly-ins, as older keys are
    const memberKey = ApiKeys.createKey(`Smoke news member ${stamp}`, ma, 'newsletter');
    record((await req(keysPath)).status === 403, 'an ordinary member has no API keys page');
    Users.setBoardRole(admin.id, 'president');
    page = await req(keysPath);
    record(page.status === 200 && !page.text.includes('Smoke news fly-ins') && !page.text.includes('/api/fly-ins') && page.text.includes('/api/newsletter/approve'), 'the President, not an administrator, has one, with only their own keys on it');
    await req(`${keysPath}/${otherKey.id}/revoke`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
    record(!ApiKeys.getKey(otherKey.id).revoked_at, "and cannot revoke somebody else's");
    ApiKeys.revokeKey(otherKey.id);
    const spare = [1, 2].map((n) => ApiKeys.createKey(`Smoke news spare ${n} ${stamp}`, Users.findById(admin.id), 'newsletter').id);
    spare.forEach(ApiKeys.revokeKey);
    page = await req(keysPath);
    await req(`${keysPath}/${otherKey.id}/delete`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
    await req(`${keysPath}/delete-revoked`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
    record(/Delete all \d+ revoked keys/.test(page.text) && spare.every((id) => !ApiKeys.getKey(id)) && ApiKeys.getKey(otherKey.id), "deleting all revoked keys clears their own and leaves somebody else's");
    run('UPDATE api_keys SET revoked_at = NULL WHERE id = ?', [otherKey.id]); // used again below
    const wrong = await newKey('Smoke news wrong', 'fly-ins');
    const mine = await newKey('Smoke news mine');
    record(wrong.status === 400 && !wrong.key && mine.key && ApiKeys.findByKey(mine.key)?.scope === 'newsletter', 'the keys they make are for the newsletter and nothing else', `-> ${wrong.status}`);
    record((await api('GET', '/newsletter')).status === 401 && (await api('GET', '/newsletter', otherKey.key)).status === 403 && (await api('GET', '/fly-ins', mine.key)).status === 403 && (await api('GET', '/fly-ins', otherKey.key)).status === 200, 'each key works only for its own purpose');
    record((await api('GET', '/newsletter', memberKey.key)).status === 403 && (await api('PUT', '/newsletter/message', memberKey.key, { message: 'x' })).status === 403 && !current(), "a member's key cannot touch the newsletter");

    // No draft yet: nothing to sample or approve, and bad requests do not make one.
    r = await api('GET', '/newsletter', mine.key);
    record(r.status === 200 && r.json.status === 'none' && r.json.month === thisMonth, 'the API says when there is no draft');
    record((await api('POST', '/newsletter/sample', mine.key)).status === 404 && (await api('POST', '/newsletter/approve', mine.key, { revision: 1 })).status === 404, 'nothing to sample or approve yet');
    const bad = [];
    for (const body of [{}, { message: '  ' }, { message: 5 }, { message: 'x'.repeat(10_001) }, { message: Newsletter.MESSAGE_PLACEHOLDER }]) bad.push((await api('PUT', '/newsletter/message', mine.key, body)).status);
    bad.push((await api('PUT', '/newsletter/message', mine.key, '{oops')).status, (await api('PUT', '/newsletter/message', mine.key, 'message=x', 'application/x-www-form-urlencoded')).status);
    record(String(bad) === '422,422,422,422,422,400,415' && !current(), 'a missing, empty, overlong or placeholder message is refused, and makes no draft', `-> ${bad}`);

    // The message: makes the draft, fills the placeholder, never overwrites by accident.
    r = await api('PUT', '/newsletter/message', mine.key, { message: `Hello from the **API** ${stamp}` });
    record(r.status === 201 && r.json.status === 'draft' && r.json.needs_message === false && r.json.can_approve === true && current()?.message === `Hello from the **API** ${stamp}`, 'saving a message makes the missing draft and puts the message in it', `-> ${r.status}`);
    run('UPDATE newsletters SET message = ?, coming_up = ?, revision = revision + 1 WHERE month_key = ?', [Newsletter.MESSAGE_PLACEHOLDER, `Kept section ${stamp}`, thisMonth]);
    r = await api('GET', '/newsletter', mine.key);
    record(r.json.needs_message === true && r.json.message === null && r.json.can_approve === false, 'the placeholder is reported as no message yet');
    r = await api('POST', '/newsletter/approve', mine.key, { revision: r.json.revision });
    record(r.status === 422 && current().status === 'draft', 'it cannot be approved with the placeholder in it', `-> ${r.status}`);
    r = await api('PUT', '/newsletter/message', mine.key, { message: `First ${stamp}` });
    record(r.status === 200 && current().message === `First ${stamp}` && current().coming_up === `Kept section ${stamp}`, 'an existing draft has its placeholder replaced, and the sections are left alone', `-> ${r.status}`);
    const firstRevision = r.json.revision;
    r = await api('PUT', '/newsletter/message', mine.key, { message: `Second ${stamp}` });
    record(r.status === 409 && r.json.message === `First ${stamp}` && current().message === `First ${stamp}`, 'a message already written is not overwritten', `-> ${r.status}`);
    r = await api('PUT', '/newsletter/message', mine.key, { message: `Second ${stamp}`, replace: true });
    record(r.status === 200 && current().message === `Second ${stamp}` && r.json.revision > firstRevision, 'unless asked to replace it', `-> ${r.status}`);
    const revision = r.json.revision;

    // The sample: to the key's owner, whatever the request says.
    const [samples, sentBefore] = [outbox(SAMPLE), outbox(SENT)];
    r = await api('POST', '/newsletter/sample', mine.key, { to: ma.email });
    const copy = get("SELECT to_addr, body_html FROM email_outbox WHERE subject LIKE '[SAMPLE]%' ORDER BY id DESC");
    record(r.status === 202 && outbox(SAMPLE) === samples + 1 && copy.to_addr === admin.email && copy.body_html.includes(`Second ${stamp}`) && outbox(SENT) === sentBefore, "a sample goes to the key's owner and nobody else", `-> ${r.status}`);

    // Approving: only the President of the moment, only what they have seen, only once.
    record((await api('POST', '/newsletter/approve', mine.key, { revision: firstRevision })).status === 409 && (await api('POST', '/newsletter/approve', mine.key, {})).status === 422 && current().status === 'draft', 'an out-of-date or missing revision sends nothing');
    Users.setBoardRole(pres.id, 'president'); // somebody else takes the seat
    Users.setBoardRole(admin.id, null);
    record((await api('POST', '/newsletter/approve', mine.key, { revision })).status === 403, "a former President's key stops working");
    run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
    r = await api('GET', '/newsletter', mine.key);
    const adminTry = await api('POST', '/newsletter/approve', mine.key, { revision });
    record(r.status === 200 && r.json.can_approve === false && adminTry.status === 403 && current().status === 'draft' && outbox(SENT) === sentBefore, "an administrator's key can read but not approve", `-> ${adminTry.status}`);
    record(get("SELECT COUNT(*) AS n FROM audit_log WHERE action = 'api.newsletter.approve_refused' AND detail LIKE ?", [`%${stamp}`]).n === 1, 'and the refusal is in the activity log');
    page = await req(keysPath);
    record(page.text.includes('Smoke news fly-ins') && page.text.includes('<select id="scope"') && !page.text.includes(mine.key), 'administrators see every key listed, but never the key itself');
    const presKey = ApiKeys.createKey(`Smoke news president ${stamp}`, pres, 'newsletter');
    run("UPDATE users SET status = 'suspended' WHERE id = ?", [pres.id]);
    record((await api('POST', '/newsletter/approve', presKey.key, { revision })).status === 403, "a suspended owner's key does nothing");
    run("UPDATE users SET status = 'active' WHERE id = ?", [pres.id]);

    Scheduler.setPaused(true);
    r = await api('POST', '/newsletter/approve', presKey.key, { revision });
    record(r.status === 202 && r.json.status === 'approved' && outbox(SENT) === sentBefore, 'approved while sending is paused, it waits', `-> ${r.status}`);
    Scheduler.setPaused(false);
    r = await api('PUT', '/newsletter/message', presKey.key, { message: `Third ${stamp}`, replace: true });
    record(r.status === 200 && r.json.status === 'draft', 'a change after approval needs approving again');
    const again = await Promise.all([1, 2].map(() => api('POST', '/newsletter/approve', presKey.key, { revision: r.json.revision })));
    const sentNow = outbox(SENT) - sentBefore;
    const done = current();
    record(String(again.map((x) => x.status).sort()) === '200,409' && done.status === 'sent' && sentNow === done.recipients && sentNow === Newsletter.audience().length && mailTo(ma, 'newsletter:') >= 1, "the President's own key approves it, and it goes to members once, even when asked twice", `-> ${again.map((x) => x.status)}, ${sentNow} sent`);
    record(get("SELECT COUNT(*) AS n FROM newsletter_events WHERE newsletter_id = ? AND action = 'approved' AND detail LIKE '%Through the API%'", [done.id]).n === 2, 'its history says it was approved through the API');
    record((await api('PUT', '/newsletter/message', presKey.key, { message: 'Late', replace: true })).status === 409 && (await api('POST', '/newsletter/sample', presKey.key)).status === 409 && current().message === `Third ${stamp}`, 'once sent it cannot be changed');
    r = await api('GET', '/openapi.json');
    record(r.json?.paths?.['/newsletter/message']?.put && r.json.paths['/newsletter/sample']?.post && r.json.paths['/newsletter/approve']?.post, 'the newsletter calls are in the OpenAPI description');

    run('DELETE FROM newsletters WHERE id = ?', [done.id]);
    run('DELETE FROM api_keys WHERE name LIKE ?', [`Smoke news % ${stamp}`]);
  }

  // The list behind "New on the website", and hostile text.
  record(new Set(SITE_UPDATES.map((u) => u.id)).size === SITE_UPDATES.length && SITE_UPDATES.every((u) => parseLocal(u.date) && u.title && u.text), 'every website update has its own id, a real date, a title and text');
  const hostile = newsletterEmail({
    name: '<b>N</b>', subject: 's', monthLabel: '<i>M', message: '<script>x</script><img src=x onerror=1>[a](javascript:alert(1))<p style="position:fixed">p</p>\n\n[b](javascript:alert(1)) end',
    sections: [{ heading: '<svg onload=1>', md: '<iframe src=x></iframe>' }], unsubscribeLink: 'https://x.test/u', accountLink: 'https://x.test/a',
  });
  record(!/<script|<img src="?x|<svg|<iframe|href="javascript:|<b>N|position:fixed/.test(hostile.html) && hostile.html.includes('end</p>'), 'markup cannot get into the newsletter email');

  // Clean up.
  for (const id of flyIds) Flyins.deleteEvent(id);
  for (const id of toolIds) run('DELETE FROM tools WHERE id = ?', [id]);
  for (const u of [ma, pending]) run('DELETE FROM membership_applications WHERE email = ?', [u.email]);
  run('DELETE FROM users WHERE id = ?', [pending.id]);
  clearFuture();
  run('DELETE FROM builds WHERE id = ?', [buildId]);
  for (const id of postIds) Posts.deletePost(id);
  for (const id of eventIds) {
    run('DELETE FROM scheduled_sends WHERE event_id = ?', [id]);
    run('DELETE FROM events WHERE id = ?', [id]);
  }
  run("DELETE FROM email_outbox WHERE subject LIKE '%newsletter%' OR subject LIKE ?", [`%${stamp}%`]);
  Users.setBoardRole(admin.id, oldOffice);
  for (const u of [pres, ma, mb, mc]) {
    run('DELETE FROM email_outbox WHERE to_addr = ?', [u.email]);
    run('DELETE FROM users WHERE id = ?', [u.id]);
  }
  if (heldPres && heldPres.id !== admin.id) Users.setBoardRole(heldPres.id, 'president');
  Scheduler.setPaused(wasPaused);
  console.log = realLog;
}

console.log('\nDashboard to do');
{
  const stamp = Date.now();
  const oldRole = admin.role;
  const oldOffice = Users.findById(admin.id).board_role;
  const held = ['president', 'vice_president', 'secretary', 'treasurer'].map((o) => [o, Users.listBoard().find((u) => u.board_role === o)]);
  const wasPaused = Scheduler.isPaused();
  const t = (suffix) => `Mock ${suffix} ${stamp}`;
  const ts = new Date().toISOString();
  const addDoc = (suffix, status, createdBy, { submittedBy = null, published = false } = {}) => {
    const id = Number(run(
      `INSERT INTO documents (kind, title, status, visibility, created_by, created_at, updated_at, next_version)
       VALUES ('minutes', ?, ?, 'board', ?, ?, ?, 2)`, [t(suffix), status, createdBy, ts, ts]
    ).lastInsertRowid);
    const vid = Number(run(
      `INSERT INTO document_versions (document_id, number, original_name, stored_name, mime, size, sha256, created_by, created_at, submitted_by, submitted_at)
       VALUES (?, 1, 'x.pdf', ?, 'application/pdf', 1, 'ab', ?, ?, ?, ?)`, [id, `${stamp}${id}`.padEnd(32, '0').slice(0, 32), createdBy, ts, submittedBy, submittedBy ? ts : null]
    ).lastInsertRowid);
    if (published) run('UPDATE documents SET published_version_id = ? WHERE id = ?', [vid, id]);
    return id;
  };
  const docA = addDoc('A review', 'in_review', admin.id, { submittedBy: admin.id });
  const docB = addDoc('B changes', 'changes_requested', admin.id, { submittedBy: admin.id });
  const docC = addDoc('C publish', 'approved', null);
  const docD = addDoc('D draft', 'draft', admin.id);
  const evt = Number(run(
    `INSERT INTO events (slug, title, starts_at, kind, status, created_at, updated_at)
     VALUES (?, ?, ?, 'meeting', 'published', ?, ?)`, [`mock-todo-${stamp}`, t('Meeting'), new Date(Date.now() + 10 * 86_400_000).toISOString(), ts, ts]
  ).lastInsertRowid);
  run(`INSERT INTO notices (event_id, occurrence_key, subject, status, send_at, created_at, updated_at)
       VALUES (?, ?, 'x', 'draft', ?, ?, ?)`, [evt, `event:${evt}:mock-${stamp}`, new Date(Date.now() - 86_400_000).toISOString(), ts, ts]);
  const app = Number(run(`INSERT INTO membership_applications (first_name, last_name, email, message, created_at) VALUES ('Mock', 'Applicant', ?, 'hi', ?)`, [`mock.todo.${stamp}@example.com`, ts]).lastInsertRowid);
  const msg = Number(run(`INSERT INTO contact_messages (name, email, message, created_at) VALUES ('Mock', ?, 'hi', ?)`, [`mock.todo.${stamp}@example.com`, ts]).lastInsertRowid);

  const as = async (role, office) => {
    run('UPDATE users SET role = ? WHERE id = ?', [role, admin.id]);
    Users.setBoardRole(admin.id, office);
    return (await req('/members')).text;
  };
  const has = (html, text) => html.includes(text);

  let h = await as('member', null);
  record(!has(h, 'id="todo-heading"'), 'an ordinary member has no To do section');

  h = await as('member', 'president');
  record(has(h, 'id="todo-heading"') && has(h, `Review: ${t('A review')}`) && has(h, `Approve the notice for ${t('Meeting')}`) && has(h, `Publish: ${t('C publish')}`), 'the President sees documents to review and publish, and notices to approve');
  record(has(h, `Changes requested: ${t('B changes')}`) && has(h, `Send for review: ${t('D draft')}`), 'and their own documents that need them');
  record(!has(h, 'membership request') && !has(h, 'to answer'), 'but none of the administrator items');
  record(/Was due|already/.test(h) || has(h, 'It was due to go to members already'), 'an overdue notice says so');

  h = await as('member', 'secretary');
  record(!has(h, `Review: ${t('A review')}`) && has(h, `Approve the notice for ${t('Meeting')}`) && has(h, `Publish: ${t('C publish')}`), 'the Secretary approves notices and publishes, but does not review documents');

  h = await as('member', 'treasurer');
  record(!has(h, 'Approve the notice') && !has(h, 'Publish:') && !has(h, 'Review:') && has(h, `Changes requested: ${t('B changes')}`), 'the Treasurer sees only their own documents');

  h = await as('admin', null);
  record(has(h, 'membership request') && has(h, 'to answer') && !has(h, 'Approve the notice') && !has(h, `Review: ${t('A review')}`), 'an administrator who is not an officer sees site items, not the board\'s');
  Scheduler.setPaused(true);
  h = (await req('/members')).text;
  record(has(h, 'Scheduled sending is paused'), 'and is told when sending is paused');
  Scheduler.setPaused(wasPaused);

  for (const id of [docA, docB, docC, docD]) run('DELETE FROM documents WHERE id = ?', [id]);
  h = await as('member', 'treasurer');
  record(has(h, 'id="todo-heading"') && has(h, 'all caught up'), 'an officer with nothing waiting is told so');

  run('DELETE FROM notices WHERE event_id = ?', [evt]);
  run('DELETE FROM events WHERE id = ?', [evt]);
  run('DELETE FROM membership_applications WHERE id = ?', [app]);
  run('DELETE FROM contact_messages WHERE id = ?', [msg]);
  run('UPDATE users SET role = ? WHERE id = ?', [oldRole, admin.id]);
  Users.setBoardRole(admin.id, oldOffice);
  for (const [office, u] of held) if (u && !Users.findById(u.id).board_role) Users.setBoardRole(u.id, office);
}

console.log('\nReminders for every kind of event, and updates');
{
  const realLog = console.log;
  console.log = (...args) => {
    const first = String(args[0] ?? '');
    if (first.includes('outbox #') || first.startsWith('[scheduler]') || first.startsWith('[notices]')) return;
    realLog(...args);
  };
  const stamp = Date.now();
  const title = `Smoke Kind ${stamp}`;
  const oldRole = admin.role;
  const wasPaused = Scheduler.isPaused();
  const mk = (tag, extra = '') => {
    const u = Users.createUser({ email: `smoke.kind.${tag}.${stamp}@example.com`, firstName: tag, lastName: 'Kind', role: 'member', status: 'active' });
    if (extra) run(extra, [u.id]);
    return u;
  };
  const a = mk('A');
  const b = mk('B', 'UPDATE users SET mail_reminders = 0 WHERE id = ?');
  const ids = [];
  const addEvent = (label, kind, startsAt, extra = {}) => {
    const id = Number(run(
      `INSERT INTO events (slug, title, starts_at, kind, status, reminders, rain_date, location_name, city, state, created_at, updated_at)
       VALUES (?, ?, ?, ?, ?, ?, ?, 'Hangar 2', 'Selkirk', 'NY', ?, ?)`,
      [`smoke-kind-${label}-${stamp}`, `${title} ${label}`, startsAt.toISOString(), kind, extra.status ?? 'published', extra.reminders ?? null,
        extra.rain ?? null, new Date().toISOString(), new Date().toISOString()]
    ).lastInsertRowid);
    ids.push(id);
    return id;
  };
  const mailTo = (u, like) => get('SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [u.email, `%${like}%`]).n;
  const items = (id, now) => Scheduler.plan({ now }).filter((p) => p.event.id === id).map((p) => p.lead);
  const start = zonedToUtc(2031, 11, 13, 19, 0);
  const before = new Date(start.getTime() - 20 * 86_400_000);

  // What each type sends by default.
  const expected = { meeting: ['day'], workshop: ['day'], 'fly-in': ['week', 'day'], 'young-eagles': ['week', 'day'], social: [], chapter: [] };
  for (const [kind, leads] of Object.entries(expected)) {
    const id = addEvent(`k-${kind}`, kind, start);
    record(JSON.stringify(items(id, before)) === JSON.stringify(leads), `a ${kind} event sends ${leads.length ? leads.join(' and ') : 'no'} reminder${leads.length === 1 ? '' : 's'} by default`, JSON.stringify(items(id, before)));
  }
  record(items(addEvent('s-day', 'social', start, { reminders: 'day' }), before).join() === 'day', 'a social can be given a reminder');
  record(items(addEvent('m-off', 'meeting', start, { reminders: 'off' }), before).length === 0, 'a meeting can have its reminder switched off');
  record(items(addEvent('w-both', 'workshop', start, { reminders: 'week_and_day' }), before).join() === 'week,day', 'a workshop can be given both');
  record(items(addEvent('draft', 'fly-in', start, { status: 'draft' }), before).length === 0 && items(addEvent('cxl', 'fly-in', start, { status: 'cancelled' }), before).length === 0, 'drafts and cancelled events get none');

  // A fly-in: a week before, then the day before; members who opted out are left out.
  const fly = addEvent('plane', 'fly-in', start, { rain: zonedToUtc(2031, 11, 14, 0, 0).toISOString() });
  const weekDue = Scheduler.reminderDueAt(get('SELECT * FROM events WHERE id = ?', [fly]), 'week');
  const dayDue = Scheduler.reminderDueAt(get('SELECT * FROM events WHERE id = ?', [fly]), 'day');
  record(toLocalInput(weekDue) === '2031-11-06T09:00' && toLocalInput(dayDue) === '2031-11-12T09:00', 'the week-before reminder is 9:00 a week ahead, the other the morning before');
  await Scheduler.tick({ now: new Date(weekDue.getTime() + 3600_000) });
  record(mailTo(a, `Coming up: ${title} plane`) === 1 && mailTo(a, `Reminder: ${title} plane`) === 0, 'a week ahead, members get the first reminder');
  record(mailTo(b, `${title} plane`) === 0, 'a member who turned reminders off gets neither');
  const wk = get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [a.email, `Coming up: ${title} plane%`]);
  record(/a week away/.test(wk.body_text) && /Rain date: Friday, November 14/.test(wk.body_text) && !/2031-1/.test(wk.body_text) && /\/unsubscribe\//.test(wk.body_html), 'it reads right: a week away, a proper rain date, an unsubscribe link');
  await Scheduler.tick({ now: new Date(weekDue.getTime() + 2 * 3600_000) });
  record(mailTo(a, `Coming up: ${title} plane`) === 1, 'it is not sent twice');
  await Scheduler.tick({ now: new Date(dayDue.getTime() + 3600_000) });
  record(mailTo(a, `Reminder: ${title} plane`) === 1 && mailTo(a, `Coming up: ${title} plane`) === 1, 'the day before, the second one goes');

  // The event form carries the setting.
  const form = await req('/members/admin/events/new');
  record(/name="reminders"/.test(form.text), 'the event form has the reminders setting');
  let r = await multipart('/members/admin/events/new', {
    _csrf: csrfFrom(form.text), title: `${title} Form`, starts_at: '2031-12-11T19:00', kind: 'workshop', status: 'published', reminders: 'week_and_day',
  });
  const made = get('SELECT * FROM events WHERE title = ?', [`${title} Form`]);
  if (made) ids.push(made.id);
  record(made?.reminders === 'week_and_day', 'it is saved with the event', `-> ${r.status}`);
  const edit = await req(`/members/admin/events/${made.id}/edit`);
  record(/<option value="week_and_day" selected>/.test(edit.text), 'and shown again when editing');

  // Typed times: a date picker plus "7pm"-style text for start and end.
  record(/id="starts_time"[^>]*data-time-field/.test(edit.text) && !/type="datetime-local"/.test(edit.text), 'the event form takes typed times, not a time picker');
  record(/name="starts_date"[^>]*value="2031-12-11"/.test(edit.text) && /id="starts_time"[^>]*value="7:00 PM"/.test(edit.text), 'an event opens with its date and "7:00 PM"');
  r = await multipart(`/members/admin/events/${made.id}/edit`, {
    _csrf: csrfFrom(edit.text), title: `${title} Form`, starts_date: '2031-12-11', starts_time: '6:30pm', ends_date: '', ends_time: '2100', kind: 'workshop', status: 'published', reminders: 'week_and_day',
  });
  let timed = Events.getEventById(made.id);
  record(r.status === 302 && toLocalInput(timed.starts_at) === '2031-12-11T18:30' && toLocalInput(timed.ends_at) === '2031-12-11T21:00', 'typed times are saved in chapter time; an end time alone ends the same day', `${toLocalInput(timed.starts_at)} / ${toLocalInput(timed.ends_at)}`);
  r = await multipart(`/members/admin/events/${made.id}/edit`, {
    _csrf: csrfFrom(edit.text), title: `${title} Form`, starts_date: '2031-12-11', starts_time: '13pm', ends_date: '', ends_time: '', kind: 'workshop', status: 'published',
  });
  record(r.status === 400 && /Start time: With am or pm/.test(r.text) && /id="starts_time"[^>]*value="13pm"/.test(r.text), 'a bad time is refused and the form keeps what was typed');
  r = await multipart(`/members/admin/events/${made.id}/edit`, {
    _csrf: csrfFrom(edit.text), title: `${title} Form`, starts_date: '2031-12-11', starts_time: '', ends_date: '', ends_time: '', kind: 'workshop', status: 'published',
  });
  record(r.status === 400 && /Add a start time, or tick All-day/.test(r.text), 'no start time is refused unless it is all day');
  r = await multipart(`/members/admin/events/${made.id}/edit`, {
    _csrf: csrfFrom(edit.text), title: `${title} Form`, starts_date: '2031-12-12', starts_time: '', all_day: '1', ends_date: '', ends_time: '', kind: 'workshop', status: 'published', reminders: 'week_and_day',
  });
  timed = Events.getEventById(made.id);
  record(r.status === 302 && timed.all_day === 1 && toLocalInput(timed.starts_at) === '2031-12-12T00:00', 'an all-day event needs no time');

  // Telling members about a change.
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
  const ev = fly;
  const send = (kind, message, action = 'send', extra = {}) =>
    req(`/members/admin/events/${ev}/update`, { method: 'POST', body: { _csrf: csrfFrom(edit.text), kind, message, action, ...extra } });
  const page = await req(`/members/admin/events/${ev}/edit`);
  record(/Tell members about a change/.test(page.text), 'an event has a "Tell members about a change" box');
  r = await req(`/members/admin/events/${ev}/update`, { method: 'POST', body: { _csrf: csrfFrom(page.text), kind: 'update', message: 'ok', action: 'preview' } });
  record(r.status === 302 && mailTo(admin, '[PREVIEW]') === 0, 'a message that is too short is refused');
  r = await req(`/members/admin/events/${ev}/update`, { method: 'POST', body: { _csrf: csrfFrom(page.text), kind: 'update', message: 'Moved to <b>10 AM</b> because of the forecast.', action: 'preview' } });
  record(mailTo(admin, '[PREVIEW] Update') === 1 && mailTo(a, 'Update:') === 0, 'a preview goes only to the editor');
  r = await req(`/members/admin/events/${ev}/update`, { method: 'POST', body: { _csrf: csrfFrom(page.text), kind: 'update', message: 'Moved to <b>10 AM</b> because of the forecast.', action: 'send' } });
  const upd = get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject = ?', [a.email, `Update: ${title} plane`]);
  record(Boolean(upd) && mailTo(b, 'Update:') === 0, 'sending reaches members who have reminders on, and not those who turned them off');
  record(/Moved to <b>10 AM<\/b>/.test(upd.body_text) && !/<b>10 AM/.test(upd.body_html) && /&lt;b&gt;10 AM/.test(upd.body_html), "the editor's words cannot inject markup");
  r = await req(`/members/admin/events/${ev}/update`, { method: 'POST', body: { _csrf: csrfFrom(page.text), kind: 'update', message: 'Moved to <b>10 AM</b> because of the forecast.', action: 'send' } });
  record(mailTo(a, 'Update:') === 1, 'the same message is not sent twice by a double click');
  r = await req(`/members/admin/events/${ev}/update`, { method: 'POST', body: { _csrf: csrfFrom(page.text), kind: 'cancelled', message: 'Cancelled for weather. We will pick a new date soon.', action: 'send', mark_cancelled: '1' } });
  record(mailTo(a, `Cancelled: ${title} plane`) === 1 && get('SELECT status FROM events WHERE id = ?', [ev]).status === 'cancelled', 'a cancellation is sent and the event is marked cancelled');
  record(items(ev, new Date(dayDue.getTime() - 86_400_000)).length === 0, 'so no further reminders are planned for it');
  record(get('SELECT COUNT(*) AS n FROM event_updates WHERE event_id = ?', [ev]).n === 2, 'each message is recorded');
  const draftEvent = get('SELECT id FROM events WHERE slug = ?', [`smoke-kind-draft-${stamp}`]).id;
  r = await req(`/members/admin/events/${draftEvent}/update`, { method: 'POST', body: { _csrf: csrfFrom(page.text), kind: 'update', message: 'Something changed.', action: 'send' } });
  record(get('SELECT COUNT(*) AS n FROM event_updates WHERE event_id = ?', [draftEvent]).n === 0, 'nothing is sent about a draft event');
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  r = await req(`/members/admin/events/${ev}/update`, { method: 'POST', body: { _csrf: csrfFrom(page.text), kind: 'update', message: 'Not allowed to send this.', action: 'send' } });
  record(r.status === 403 && get('SELECT COUNT(*) AS n FROM event_updates WHERE event_id = ?', [ev]).n === 2, 'an ordinary member cannot send one', `-> ${r.status}`);
  run('UPDATE users SET role = ? WHERE id = ?', [oldRole, admin.id]);

  const hostile = eventUpdateEmail({
    name: '<b>N</b>', title: '<img src=x onerror=1>', cancelled: true, message: '<script>x</script>\n\n"><svg onload=1>', when: { long: 'Thu', short: 'Thu' }, where: '<i>', link: 'https://x.test/e', unsubscribeLink: 'https://x.test/u', accountLink: 'https://x.test/a',
  });
  record(!/<img src=x|<script|<svg|<b>N|<i>/.test(hostile.html), 'markup cannot get into an update email');

  for (const id of ids) {
    run('DELETE FROM event_updates WHERE event_id = ?', [id]);
    run('DELETE FROM scheduled_sends WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM notices WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM events WHERE id = ?', [id]);
  }
  run('DELETE FROM email_outbox WHERE subject LIKE ?', [`%${title}%`]);
  run("DELETE FROM email_outbox WHERE to_addr = ? AND subject LIKE '[PREVIEW]%'", [admin.email]);
  for (const u of [a, b]) {
    run('DELETE FROM email_outbox WHERE to_addr = ?', [u.email]);
    run('DELETE FROM users WHERE id = ?', [u.id]);
  }
  Scheduler.setPaused(wasPaused);
  console.log = realLog;
}

console.log('\nEvery member-facing email has an HTML version');
{
  const evil = '<img src=x onerror=1><script>x</script>"><svg onload=1>';
  const link = 'https://example.test/path?a=1&b=2';
  const mails = {
    reset: Mail.passwordResetEmail({ name: evil, link, ttlMinutes: 60 }),
    invite: Mail.inviteEmail({ name: evil, link, invitedBy: evil, ttlDays: 14 }),
    borrowRequest: Mail.borrowRequestEmail({ ownerName: evil, requesterName: evil, toolName: evil, message: evil, link, neededFrom: null, neededTo: null }),
    borrowDecision: Mail.borrowDecisionEmail({ requesterName: evil, toolName: evil, ownerName: evil, status: 'approved', reply: evil, link }),
    applicationReceived: Mail.applicationReceivedEmail({ name: evil }),
    applicationNotification: Mail.applicationNotificationEmail({ name: evil, email: evil, interest: evil, message: evil, link }),
    applicationDeclined: Mail.applicationDeclinedEmail({ name: evil, note: evil }),
    documentSubmitted: Mail.documentSubmittedEmail({ reviewerName: evil, submitterName: evil, title: evil, kind: 'Meeting minutes', version: 2, link }),
    memberMessage: Mail.memberMessageEmail({ recipientName: evil, senderName: evil, senderEmail: evil, subject: evil, message: evil, link }),
    memberMessageCopy: Mail.memberMessageCopyEmail({ senderName: evil, recipientName: evil, subject: evil, message: evil }),
    documentReviewed: Mail.documentReviewedEmail({ name: evil, reviewerName: evil, reviewerOffice: 'President', title: evil, decision: 'changes_requested', comment: evil, link }),
  };
  for (const [name, m] of Object.entries(mails)) {
    record(/<table/.test(m.html ?? '') && !/<img src=x|<script|<svg/.test(m.html) && m.text.length > 40, `${name}: has styled HTML, nothing injectable, and a plain-text copy`);
  }
  const reset = Mail.passwordResetEmail({ name: 'Ann', link, ttlMinutes: 60 });
  record(reset.text.includes(link) && reset.html.includes('href="https://example.test/path?a=1&amp;b=2"') && reset.html.split('https://example.test/path?a=1&amp;b=2').length - 1 >= 2, 'the reset link is a button and also pasted in full, in both copies');
  const sent = get("SELECT body_text, body_html FROM email_outbox WHERE subject = 'Reset your EAA Chapter 1699 password' ORDER BY id DESC LIMIT 1");
  record(!sent || (/<table/.test(sent.body_html ?? '') && /\/reset\//.test(sent.body_html) && /\/reset\//.test(sent.body_text)), 'a real reset request queues both versions');
}

console.log('\nMeeting minutes follow-up');
{
  const realLog = console.log;
  console.log = (...args) => {
    const first = String(args[0] ?? '');
    if (first.includes('outbox #') || first.startsWith('[scheduler]') || first.startsWith('[notices]')) return;
    realLog(...args);
  };
  const stamp = Date.now();
  const title = `Smoke Minutes ${stamp}`;
  const oldRole = admin.role;
  const oldOffice = Users.findById(admin.id).board_role;
  const held = ['president', 'vice_president', 'secretary'].map((o) => [o, Users.listBoard().find((u) => u.board_role === o)]);
  const wasPaused = Scheduler.isPaused();
  const mk = (tag, extra = '') => {
    const u = Users.createUser({ email: `smoke.min.${tag}.${stamp}@example.com`, firstName: tag, lastName: 'Min', role: 'member', status: 'active' });
    if (extra) run(extra, [u.id]);
    return u;
  };
  const sec = mk('Sec'); const pres = mk('Pres'); const vp = mk('Vp'); const ma = mk('A'); const mb = mk('B', 'UPDATE users SET mail_meeting_notices = 0 WHERE id = ?');
  Users.setBoardRole(sec.id, 'secretary'); Users.setBoardRole(pres.id, 'president'); Users.setBoardRole(vp.id, 'vice_president');
  Users.setBoardRole(admin.id, null);
  const ids = []; const docs = [];
  const addEvent = (label, startsAt, expected = 1) => {
    const id = Number(run(
      `INSERT INTO events (slug, title, starts_at, kind, status, minutes_expected, created_at, updated_at)
       VALUES (?, ?, ?, 'meeting', 'published', ?, ?, ?)`,
      [`smoke-min-${label}-${stamp}`, `${title} ${label}`, startsAt.toISOString(), expected, new Date().toISOString(), new Date().toISOString()]
    ).lastInsertRowid);
    ids.push(id); return id;
  };
  const mailTo = (u, like) => get('SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [u.email, `%${like}%`]).n;
  const at = (start, days, hours = 0) => new Date(start.getTime() + days * 86_400_000 + hours * 3_600_000);
  const stateOf = (id, now) => Minutes.tasks({ now }).find((t) => t.event.id === id)?.state;
  const addDoc = (kind, status, { eventId = null, date = null } = {}) => {
    const ts = new Date().toISOString();
    const id = Number(run(`INSERT INTO documents (kind, title, status, visibility, meeting_date, event_id, created_by, created_at, updated_at, next_version)
      VALUES (?, ?, ?, 'board', ?, ?, ?, ?, ?, 2)`, [kind, `${title} doc`, status, date, eventId, sec.id, ts, ts]).lastInsertRowid);
    run(`INSERT INTO document_versions (document_id, number, original_name, stored_name, mime, size, sha256, created_by, created_at)
      VALUES (?, 1, 'm.pdf', ?, 'application/pdf', 1, 'ab', ?, ?)`, [id, `${stamp}${id}`.padEnd(32, '0').slice(0, 32), sec.id, ts]);
    docs.push(id); return id;
  };

  // The event form carries the setting.
  Users.setBoardRole(admin.id, 'treasurer');
  const form = await req('/members/admin/events/new');
  record(/name="minutes_expected"/.test(form.text), 'the event form has "Minutes are expected"');
  let r = await multipart('/members/admin/events/new', { _csrf: csrfFrom(form.text), title: `${title} Form`, starts_at: '2031-06-12T19:00', kind: 'meeting', status: 'published', minutes_expected: '1' });
  const made = get('SELECT * FROM events WHERE title = ?', [`${title} Form`]);
  if (made) ids.push(made.id);
  record(made?.minutes_expected === 1, 'it is saved with the event', `-> ${r.status}`);
  record(/id="minutes_expected"[^>]*checked/.test((await req(`/members/admin/events/${made.id}/edit`)).text), 'and shown ticked when editing');

  // The timeline for one meeting.
  const start = zonedToUtc(2031, 5, 8, 19, 0);
  const e1 = addEvent('one', start);
  const e0 = addEvent('none', start, 0);
  record(stateOf(e1, at(start, -1)) === undefined, 'nothing is followed before the meeting has happened');
  record(stateOf(e0, at(start, 5)) === undefined, 'a meeting without "minutes expected" is never followed');
  const dayAfter = at(start, 0, 6); // 1 AM next day, local
  record(stateOf(e1, dayAfter) === 'missing', 'afterwards the minutes are marked as needed');
  let t = todosFor(Users.findById(sec.id), { now: dayAfter });
  record(t.some((x) => x.title === `Write the minutes for ${title} one`) && !t.find((x) => x.title.includes(`${title} one`)).secondary === false, 'the Secretary has a to-do the next morning, with a Not needed button');
  record(!todosFor(Users.findById(vp.id), { now: dayAfter }).some((x) => x.title.includes(`${title} one`)), 'and nobody else does yet');
  await Minutes.runMinutes({ now: dayAfter });
  record(mailTo(sec, 'Minutes needed') === 0, 'no email yet');
  const d3 = Minutes.tasks({ now: at(start, 5) }).find((x) => x.event.id === e1).nudgeFrom;
  await Minutes.runMinutes({ now: new Date(d3.getTime() + 3600_000) });
  record(mailTo(sec, 'Minutes needed') === 1 && mailTo(pres, 'Minutes needed') === 0, 'three days on, the Secretary is emailed (and only the Secretary)');
  const nudge = get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [sec.email, `%Minutes needed: ${title} one%`]);
  record(/<table/.test(nudge.body_html ?? '') && /board\/new\?kind=minutes&event=/.test(nudge.body_text), 'it is a styled email that opens the add-minutes form for that meeting');
  await Minutes.runMinutes({ now: new Date(d3.getTime() + 2 * 3600_000) });
  await Minutes.runMinutes({ now: new Date(d3.getTime() + 25 * 3600_000) });
  record(mailTo(sec, 'Minutes needed') === 1, 'not again the same day or the next');
  await Minutes.runMinutes({ now: new Date(d3.getTime() + 2 * 86_400_000 + 3600_000) });
  record(mailTo(sec, 'Minutes needed') === 2, 'but every two days');
  const d10 = Minutes.tasks({ now: at(start, 20) }).find((x) => x.event.id === e1).escalateFrom;
  await Minutes.runMinutes({ now: new Date(d10.getTime() - 3600_000) });
  record(mailTo(pres, 'Minutes overdue') === 0, 'the President is not told early');
  await Minutes.runMinutes({ now: new Date(d10.getTime() + 3600_000) });
  record(mailTo(pres, 'Minutes overdue') === 1 && mailTo(vp, 'Minutes overdue') === 1, 'at ten days the President and Vice President are told');
  await Minutes.runMinutes({ now: new Date(d10.getTime() + 2 * 86_400_000) });
  record(mailTo(pres, 'Minutes overdue') === 1, 'only once');
  record(todosFor(Users.findById(pres.id), { now: new Date(d10.getTime() + 3600_000) }).some((x) => x.title === `Minutes overdue: ${title} one`), 'and it shows on their dashboard');

  // With no Secretary, the President is the one reminded.
  Users.setBoardRole(sec.id, null);
  const e2 = addEvent('two', start);
  const d3b = Minutes.tasks({ now: at(start, 5) }).find((x) => x.event.id === e2).nudgeFrom;
  await Minutes.runMinutes({ now: new Date(d3b.getTime() + 3600_000) });
  record(mailTo(pres, `Minutes needed: ${title} two`) === 1 && Minutes.isOwner(Users.findById(pres.id)), 'with no Secretary the President is reminded instead');
  Users.setBoardRole(sec.id, 'secretary');

  // Minutes arriving stops it. Linked to the meeting, or dated the day of it.
  const e3 = addEvent('three', start);
  const doc3 = addDoc('minutes', 'draft', { eventId: e3 });
  record(stateOf(e3, at(start, 4)) === 'draft', 'minutes linked to a meeting count as in');
  const start4 = zonedToUtc(2031, 5, 15, 19, 0);
  const e4 = addEvent('four', start4);
  addDoc('minutes', 'in_review', { date: '2031-05-15' });
  record(stateOf(e4, at(start4, 4)) === 'in_review', 'so do minutes dated the day of the meeting');
  const before = mailTo(sec, 'Minutes needed');
  await Minutes.runMinutes({ now: at(start, 4, 12) });
  record(mailTo(sec, `Minutes needed: ${title} three`) === 0 && mailTo(sec, `Minutes needed: ${title} four`) === 0 && !todosFor(Users.findById(sec.id), { now: at(start, 4) }).some((x) => /three|four/.test(x.title)), 'and then nobody is nudged and the to-do is gone');

  // The add form.
  Users.setBoardRole(admin.id, 'secretary');
  const e5 = addEvent('five', new Date(Date.now() - 2 * 86_400_000));
  const pre = await req(`/members/documents/board/new?kind=minutes&event=${e5}`);
  record(new RegExp(`<option value="${e5}" selected>`).test(pre.text) && pre.text.includes(`Meeting minutes, ${title} five`), 'the add form opens ready for that meeting');
  const pdf = Buffer.from(`%PDF-1.4\n% ${stamp}\n%%EOF\n`);
  r = await multipart('/members/documents/board', { _csrf: csrfFrom((await req(`/members/documents/board/new?kind=minutes&event=${e5}`)).text), kind: 'minutes', title: `${title} Linked`, event_id: String(e5), file: { blob: new Blob([pdf]), name: 'minutes.pdf' } });
  const linked = get('SELECT * FROM documents WHERE title = ?', [`${title} Linked`]);
  if (linked) { docs.push(linked.id); }
  record(linked?.event_id === e5 && Boolean(linked.meeting_date), 'saving it links the minutes to the meeting and fills in the date', `-> ${r.status}`);

  // Not needed.
  const e6 = addEvent('six', start);
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  Users.setBoardRole(admin.id, null);
  const tok = csrfFrom((await req('/members')).text);
  r = await req(`/members/documents/minutes/${e6}/not-needed`, { method: 'POST', body: { _csrf: tok } });
  record(r.status === 403 && stateOf(e6, at(start, 4)) === 'missing', 'an ordinary member cannot say minutes are not needed', `-> ${r.status}`);
  Users.setBoardRole(admin.id, 'secretary');
  r = await req(`/members/documents/minutes/${e6}/not-needed`, { method: 'POST', body: { _csrf: tok } });
  record(stateOf(e6, at(start, 4)) === 'not_needed' && !todosFor(Users.findById(sec.id), { now: at(start, 4) }).some((x) => x.title.endsWith('six')), 'an officer can; the to-do goes');
  const nb = mailTo(sec, `Minutes needed: ${title} six`);
  await Minutes.runMinutes({ now: at(start, 6) });
  record(mailTo(sec, `Minutes needed: ${title} six`) === nb, 'and the reminders stop');
  const bp = await req('/members/documents/board');
  record(/Meeting minutes/.test(bp.text) && bp.text.includes(`${title} five`), 'the board page lists meetings and where their minutes stand');
  r = await req(`/members/documents/minutes/${e6}/reopen`, { method: 'POST', body: { _csrf: csrfFrom(bp.text) } });
  record(stateOf(e6, at(start, 4)) === 'missing', 'and it can be reopened');

  // Publishing minutes tells members, with a link only.
  const pub = addDoc('minutes', 'approved', { eventId: e1 });
  const pubPage = await req(`/members/documents/${pub}`);
  record(/name="notify"[^>]*checked/.test(pubPage.text), 'publishing minutes offers to email members, ticked the first time');
  r = await req(`/members/documents/${pub}/publish`, { method: 'POST', body: { _csrf: csrfFrom(pubPage.text), notify: '1' } });
  const sentMail = get('SELECT * FROM email_outbox WHERE to_addr = ? AND subject LIKE ?', [ma.email, `Minutes available: ${title} doc%`]);
  record(Boolean(sentMail) && /<table/.test(sentMail.body_html) && /\/members\/documents\/\d+/.test(sentMail.body_text) && !/pdf/i.test(sentMail.body_html.replace(/documents/g, '')) && /\/unsubscribe\//.test(sentMail.body_html), 'members get a styled email with a link, not the file, and an unsubscribe link');
  record(mailTo(mb, 'Minutes available') === 0, 'a member who turned meeting notices off does not');
  record(/emailed members a link/.test((await req(`/members/documents/${pub}`)).text), 'the document history records it');
  const other = addDoc('agenda', 'approved');
  const op = await req(`/members/documents/${other}`);
  r = await req(`/members/documents/${other}/publish`, { method: 'POST', body: { _csrf: csrfFrom(op.text), notify: '1' } });
  record(mailTo(ma, 'Minutes available') === 1, 'publishing something that is not minutes emails no one');
  const pub2 = addDoc('minutes', 'approved');
  const p2 = await req(`/members/documents/${pub2}`);
  await req(`/members/documents/${pub2}/publish`, { method: 'POST', body: { _csrf: csrfFrom(p2.text) } });
  record(mailTo(ma, 'Minutes available') === 1, 'with the box unticked, nothing is sent');

  // Paused: nothing.
  Users.setBoardRole(sec.id, 'secretary');
  const e7 = addEvent('seven', start);
  Scheduler.setPaused(true);
  const dd = Minutes.tasks({ now: at(start, 5) }).find((x) => x.event.id === e7).nudgeFrom;
  await Scheduler.tick({ now: new Date(dd.getTime() + 3600_000) });
  record(mailTo(sec, `Minutes needed: ${title} seven`) === 0, 'while paused no reminder goes out');
  Scheduler.setPaused(false);
  await Scheduler.tick({ now: new Date(dd.getTime() + 3600_000) });
  record(mailTo(sec, `Minutes needed: ${title} seven`) === 1, 'the scheduler tick also runs the minutes follow-up');

  for (const id of docs) run('DELETE FROM documents WHERE id = ?', [id]);
  for (const id of ids) {
    run('DELETE FROM minutes_tasks WHERE event_id = ?', [id]);
    run('DELETE FROM scheduled_sends WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM notices WHERE occurrence_key LIKE ?', [`event:${id}:%`]);
    run('DELETE FROM events WHERE id = ?', [id]);
  }
  run('DELETE FROM email_outbox WHERE subject LIKE ?', [`%${title}%`]);
  for (const u of [sec, pres, vp, ma, mb]) {
    run('DELETE FROM email_outbox WHERE to_addr = ?', [u.email]);
    run('DELETE FROM users WHERE id = ?', [u.id]);
  }
  Scheduler.setPaused(wasPaused);
  console.log = realLog;
  run('UPDATE users SET role = ? WHERE id = ?', [oldRole, admin.id]);
  Users.setBoardRole(admin.id, oldOffice);
  for (const [office, u] of held) if (u && Users.findById(u.id) && !Users.findById(u.id).board_role) Users.setBoardRole(u.id, office);
}

console.log('\nDirectory photos');
{
  const u = Users.createUser({ email: `smoke.photo.${Date.now()}@example.com`, firstName: 'Photo', lastName: 'Person', role: 'member', status: 'active' });
  const v = Users.createUser({ email: `smoke.nophoto.${Date.now()}@example.com`, firstName: 'Nophoto', lastName: 'Person', role: 'member', status: 'active' });
  run("UPDATE users SET avatar_path = 'avatars/smoke-test.webp' WHERE id = ?", [u.id]);
  const page = (await req('/members/directory')).text;
  const card = (name) => page.slice(page.indexOf(`>${name} Person<`) - 900, page.indexOf(`>${name} Person<`));
  record(/avatar-zoomable/.test(card('Photo')) && /member-card/.test(page), 'a member with a photo gets the hover-to-enlarge photo');
  record(!/avatar-zoomable/.test(card('Nophoto')) && /avatar-initials/.test(card('Nophoto')), 'a member with only initials does not');
  run('DELETE FROM users WHERE id IN (?, ?)', [u.id, v.id]);
}

console.log('\nEvent form');
{
  const page = (await req('/members/admin/events/new')).text;
  record((page.match(/form-actions-sticky/g) ?? []).length === 1 && /form-actions form-actions-sticky">\s*<button type="submit" class="btn btn-primary">Create event/.test(page), "the event form's Save and Cancel are pinned to the bottom of the screen");
}

console.log('\nChapter time');
{
  // Event times are typed in chapter (Eastern) time and must not depend on the
  // server's own zone. Fly runs in UTC; a developer's machine usually does
  // not, which is how 7 PM once became 3 PM on the live site unnoticed. So
  // force UTC here, whatever zone this suite runs in.
  const saved = process.env.TZ;
  process.env.TZ = 'UTC';
  const winter = parseLocal('2026-12-10T19:00')?.toISOString();
  const summer = parseLocal('2026-07-04T19:00')?.toISOString();
  record(winter === '2026-12-11T00:00:00.000Z', '7 PM in December is stored as 7 PM Eastern', `-> ${winter}`);
  record(summer === '2026-07-04T23:00:00.000Z', '7 PM in July is stored as 7 PM Eastern', `-> ${summer}`);
  record(toLocalInput(winter) === '2026-12-10T19:00', 'the edit form shows the time that was typed', `-> ${toLocalInput(winter)}`);
  record(
    toLocalDateInput(parseLocal('2026-12-11')?.toISOString()) === '2026-12-11',
    'a date-only field keeps its day',
    `-> ${toLocalDateInput(parseLocal('2026-12-11')?.toISOString())}`
  );
  record(parseLocal('2026-02-30') === null, 'an impossible date is rejected');
  if (saved === undefined) delete process.env.TZ;
  else process.env.TZ = saved;
}

/* -------------------------------------------- failed mail: view, dismiss */
console.log('\nFailed mail can be opened, dismissed and is then no longer reported');
{
  // Rows the worker gave up on, written directly: the suite runs with no
  // transport, so nothing can actually fail. Addresses are on reserved domains.
  const stamp = new Date().toISOString();
  const failRow = (to, error) =>
    Number(
      run(
        `INSERT INTO email_outbox (to_addr, subject, body_text, created_at, attempts, last_attempt_at, error)
         VALUES (?, 'Smoke failed mail', 'SECRET-BODY-TOKEN', ?, 6, ?, ?)`,
        [to, stamp, stamp, error]
      ).lastInsertRowid
    );
  const baseline = Mail.outboxHealth().abandoned;
  // Failures already in this database, so "dismiss all" can be undone after.
  const already = all(
    'SELECT id FROM email_outbox WHERE sent_at IS NULL AND next_attempt_at IS NULL AND error IS NOT NULL AND dismissed_at IS NULL'
  ).map((r) => r.id);
  const a = failRow('smoke.fail.a@example.invalid', '550 mailbox unavailable');
  const b = failRow('smoke.fail.b@example.invalid', '550 mailbox unavailable');
  const skipped = failRow('smoke.fail.c@example.invalid', Mail.SUPPRESSED_ERROR);
  record(Mail.outboxHealth().abandoned === baseline + 2, 'two failures counted; a reserved-domain skip is not');

  const log = await req('/members/admin/log');
  record(log.text.includes(`/members/admin/log/mail/${a}/dismiss`), 'the log offers Dismiss on a failed message');
  record(!log.text.includes(`/members/admin/log/mail/${skipped}/retry`), 'a reserved-domain skip offers no Retry');

  const view = await req(`/members/admin/log/mail/${a}`);
  record(view.status === 200 && view.text.includes('550 mailbox unavailable'), 'the message page opens and shows the error', `→ ${view.status}`);

  const one = await req(`/members/admin/log/mail/${a}/dismiss`, { method: 'POST', body: { _csrf: csrfFrom(log.text) } });
  record(one.status === 302, 'dismiss one failure', `→ ${one.status}`);
  record(Mail.outboxHealth().abandoned === baseline + 1, 'it is no longer counted');

  const log2 = await req('/members/admin/log');
  const all1 = await req('/members/admin/log/mail/dismiss-failed', { method: 'POST', body: { _csrf: csrfFrom(log2.text) } });
  record(all1.status === 302, 'dismiss all failures', `→ ${all1.status}`);
  record(Mail.outboxHealth().abandoned === 0, 'none are counted any more');
  const me = Users.findByEmail(EMAIL);
  record(!todosFor(me).some((t) => t.kind === 'Email'), 'the dashboard no longer lists undelivered email');

  const log3 = await req('/members/admin/log');
  record(!log3.text.includes('could not be delivered'), 'the activity log warning is gone');

  // Retrying a dismissed message puts it back in play; failing again would report it.
  Mail.requeueMail(b);
  record(get('SELECT dismissed_at FROM email_outbox WHERE id = ?', [b]).dismissed_at === null, 'retry clears the dismissal');

  run('DELETE FROM email_outbox WHERE id IN (?, ?, ?)', [a, b, skipped]);
  for (const id of already) run('UPDATE email_outbox SET dismissed_at = NULL, dismissed_by = NULL WHERE id = ?', [id]);
  record(Mail.outboxHealth().abandoned === baseline, 'failures that were already here are left as they were');
}

console.log('\nBoard members and board-only documents');
{
  const stamp = Date.now();
  const pdf = (body) => Buffer.from(`%PDF-1.4\n% ${body}\n%%EOF\n`);
  const upload = (name, buf) => ({ blob: new Blob([buf], { type: 'application/pdf' }), name });
  const oldOffice = Users.findById(admin.id).board_role;
  const heldPres = Users.listBoard().find((u) => u.board_role === 'president' && u.id !== admin.id);

  // Any number of people can be a Board member; naming one releases nobody.
  const b1 = Users.createUser({ email: `smoke.bm1.${stamp}@example.com`, firstName: 'Bea', lastName: 'One', role: 'member', status: 'active' });
  const b2 = Users.createUser({ email: `smoke.bm2.${stamp}@example.com`, firstName: 'Bea', lastName: 'Two', role: 'member', status: 'active' });
  let edit = await req(`/members/admin/members/${b1.id}/edit`);
  record(edit.text.includes('value="board_member"'), 'the office list offers Board member');
  let r = await req(`/members/admin/members/${b1.id}/edit`, { method: 'POST', body: { _csrf: csrfFrom(edit.text), first_name: 'Bea', last_name: 'One', email: b1.email, phone: '', eaa_number: '', office: 'board_member' } });
  record(r.status === 302 && Users.findById(b1.id).board_role === 'board_member', 'an admin can make someone a Board member', `-> ${r.status}`);
  const released = Users.setBoardRole(b2.id, 'board_member');
  record(!released && Users.findById(b1.id).board_role === 'board_member' && Users.findById(b2.id).board_role === 'board_member', 'two people can be Board members at once');
  record(Users.isBoard(Users.findById(b2.id)) && !Users.canApprove(Users.findById(b2.id)) && !Users.canPublish(Users.findById(b2.id)), 'a Board member is on the board but does not approve or publish');
  const dir = await req('/members/directory');
  record(dir.text.includes('Board member'), 'the directory shows the Board member seat');

  // A Board member has the board workspace and can add and send documents.
  Users.setBoardRole(admin.id, 'board_member');
  r = await req('/members/documents/board');
  record(r.status === 200, 'a Board member can open the board workspace', `-> ${r.status}`);
  const form = await req('/members/documents/board/new');
  record(form.text.includes('name="audience" value="board"'), 'the add form has the board-only switch');
  const boardTitle = `Smoke board-only ${stamp}`;
  r = await multipart('/members/documents/board', { _csrf: csrfFrom(form.text), kind: 'financial', title: boardTitle, audience: 'board', file: upload('fin.pdf', pdf(`fin ${stamp}`)) });
  const bdoc = get('SELECT * FROM documents WHERE title = ?', [boardTitle]);
  record(r.status === 302 && bdoc?.audience === 'board', 'a Board member can add a board-only document', `-> ${r.status}`);
  let page = await req(`/members/documents/${bdoc.id}`);
  r = await req(`/members/documents/${bdoc.id}/submit`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(r.status === 302 && get('SELECT status FROM documents WHERE id = ?', [bdoc.id]).status === 'in_review', 'and send it for review');
  page = await req(`/members/documents/${bdoc.id}`);
  r = await req(`/members/documents/${bdoc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(page.text), version: '1', decision: 'approved' } });
  record(r.status === 403, 'but cannot approve it', `-> ${r.status}`);

  // The President approves and publishes: it goes to the board library, not to members.
  Users.setBoardRole(admin.id, 'president');
  page = await req(`/members/documents/${bdoc.id}`);
  await req(`/members/documents/${bdoc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(page.text), version: '1', decision: 'approved' } });
  page = await req(`/members/documents/${bdoc.id}`);
  record(page.text.includes('Publish to the board library'), 'publishing a board-only document says where it goes');
  r = await req(`/members/documents/${bdoc.id}/publish`, { method: 'POST', body: { _csrf: csrfFrom(page.text), notify: '1' } });
  const after = get('SELECT * FROM documents WHERE id = ?', [bdoc.id]);
  record(r.status === 302 && after.published_version_id && after.visibility === 'board', 'published board-only documents stay board-only');
  record(!get("SELECT id FROM document_events WHERE document_id = ? AND action = 'members_emailed'", [bdoc.id]), 'members are not emailed about a board-only document');
  const boardMail = (to) => get("SELECT id FROM email_outbox WHERE to_addr = ? AND subject = ?", [to, `Board document published: ${boardTitle}`]);
  record(boardMail(b1.email) && boardMail(b2.email), 'everyone on the board is emailed a link when it is published');
  record(!boardMail(EMAIL), 'except whoever published it');
  record(get("SELECT id FROM document_events WHERE document_id = ? AND action = 'board_emailed'", [bdoc.id]), 'the history records that the board was told');
  let archive = await req('/members/documents');
  record(archive.text.includes('Board library') && archive.text.includes(boardTitle), 'the board sees it in the board library');

  // Members never see it.
  Users.setBoardRole(admin.id, null);
  archive = await req('/members/documents');
  record(!archive.text.includes(boardTitle) && !archive.text.includes('Board library'), 'members do not see board-only documents in the archive');
  r = await req(`/members/documents/${bdoc.id}`);
  record(r.status === 404, 'nor open one', `-> ${r.status}`);
  r = await req(`/members/documents/${bdoc.id}/download`);
  record(r.status === 404, 'nor download one', `-> ${r.status}`);

  // A members' document, published, then switched to board only.
  Users.setBoardRole(admin.id, 'president');
  const memTitle = `Smoke members doc ${stamp}`;
  const f2 = await req('/members/documents/board/new');
  await multipart('/members/documents/board', { _csrf: csrfFrom(f2.text), kind: 'newsletter', title: memTitle, audience: 'members', file: upload('n.pdf', pdf(`n ${stamp}`)) });
  const mdoc = get('SELECT * FROM documents WHERE title = ?', [memTitle]);
  page = await req(`/members/documents/${mdoc.id}`);
  await req(`/members/documents/${mdoc.id}/submit`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  await req(`/members/documents/${mdoc.id}/review`, { method: 'POST', body: { _csrf: csrfFrom(page.text), version: '1', decision: 'approved' } });
  await req(`/members/documents/${mdoc.id}/publish`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(get('SELECT visibility FROM documents WHERE id = ?', [mdoc.id]).visibility === 'members', 'a members document publishes to members');

  Users.setBoardRole(admin.id, 'board_member');
  page = await req(`/members/documents/${mdoc.id}`);
  r = await req(`/members/documents/${mdoc.id}/audience`, { method: 'POST', body: { _csrf: csrfFrom(page.text), audience: 'board' } });
  record(r.status === 403 && get('SELECT visibility FROM documents WHERE id = ?', [mdoc.id]).visibility === 'members', 'a Board member cannot take a published document away from members', `-> ${r.status}`);

  Users.setBoardRole(admin.id, 'president');
  page = await req(`/members/documents/${mdoc.id}`);
  record(page.text.includes('Who it is for'), 'the President sees the switch');
  r = await req(`/members/documents/${mdoc.id}/audience`, { method: 'POST', body: { _csrf: csrfFrom(page.text), audience: 'board' } });
  let m2 = get('SELECT * FROM documents WHERE id = ?', [mdoc.id]);
  record(r.status === 302 && m2.audience === 'board' && m2.visibility === 'board', 'switching to board only takes it away from members at once');
  Users.setBoardRole(admin.id, null);
  r = await req(`/members/documents/${mdoc.id}/download`);
  record(r.status === 404, 'members can no longer download it', `-> ${r.status}`);

  Users.setBoardRole(admin.id, 'president');
  page = await req(`/members/documents/${mdoc.id}`);
  await req(`/members/documents/${mdoc.id}/audience`, { method: 'POST', body: { _csrf: csrfFrom(page.text), audience: 'members' } });
  m2 = get('SELECT * FROM documents WHERE id = ?', [mdoc.id]);
  record(m2.audience === 'members' && m2.visibility === 'board' && m2.published_version_id === null, 'switching back to members does not show it until it is published again');
  page = await req(`/members/documents/${mdoc.id}`);
  record(page.text.includes('Publish to members'), 'and offers to publish it');
  r = await req(`/members/documents/${mdoc.id}/audience`, { method: 'POST', body: { _csrf: csrfFrom(page.text), audience: 'everyone' } });
  record(get('SELECT audience FROM documents WHERE id = ?', [mdoc.id]).audience === 'members', 'an unknown audience is refused');

  // Tidy up.
  for (const d of [bdoc, mdoc]) {
    for (const v of all('SELECT stored_name FROM document_versions WHERE document_id = ?', [d.id])) {
      const p = documentPath(v.stored_name);
      if (p && fs.existsSync(p)) fs.unlinkSync(p);
    }
    run('DELETE FROM documents WHERE id = ?', [d.id]);
  }
  Users.setBoardRole(admin.id, oldOffice ?? null);
  if (heldPres) Users.setBoardRole(heldPres.id, 'president');
  run('DELETE FROM users WHERE id IN (?, ?)', [b1.id, b2.id]);
}

// member-import: one-off. Remove this section with src/member-import/.
console.log('\nMember list import');
{
  const stamp = Date.now();
  const em = (n) => `smoke.imp.${n}.${stamp}@example.net`;
  const csvRows = [
    ['Status', 'First Name', 'Last Name', 'E-mail 1 - Value', 'Phone 1 - Value', 'EAA #'],
    ['Active - Dues Paid', 'Thom', 'Besch', em('thom'), '+15187286717', '315580'],
    ['Active Dues Pending', 'DAVE', 'barnard', em('dave'), '(518) 428-9002', '829338'],
    ['Active - Dues Paid', 'Andy', "O'Gelston", em('andy'), '802-735-4565', '105244'],
    ['Interested but not Active', 'Bob', 'Benson', em('bob'), '(518) 414-1828', '1188609'],
    ['Active - Dues Paid', 'Gus', 'Holland', '', '', ''],
    ['Active - Dues Paid', 'Steve', 'Gavitt', `smoke.imp.typo.${stamp}@gmial.com`, '', ''],
    ['Active - Dues Paid', 'Dave & Sue', 'Calvin', em('calvin'), '', ''],
    ['Active - Dues Paid', 'Joe', 'Granito', em('thom').toUpperCase(), '', ''],
    ['Active - Dues Paid', 'Smoke', 'Admin', EMAIL, '', ''],
    ['Active - Dues Paid', 'Elihu', 'Jerabek', em('elihu'), '12345', 'abc'],
    ['Active - Dues Paid', 'R2D2', 'Droid', em('droid'), '', ''],
    ['Active - Dues Paid', 'Two', 'Addresses', `${em('a')}; ${em('b')}`, '', ''],
    ['', '', '', '', '', ''],
    ['Active - Dues Paid', 'After', 'Blank', 'not-an-email', '', ''],
    ['Active - Dues Paid', 'Spacey', 'Address', 'spacey address@example.net', '', ''],
    ['', '', '', '', '', ''],
  ];
  const csv = csvRows.map((r) => r.map((c) => (/[",\n]/.test(c) ? `"${c.replace(/"/g, '""')}"` : c)).join(',')).join('\r\n');
  const file = (name, buf, type = 'text/csv') => ({ blob: new Blob([buf], { type }), name });

  let page = await req('/members/admin/import-members');
  record(page.status === 200 && page.text.includes('data-dropzone'), 'admins get the import page with a drop box', `-> ${page.status}`);
  run("UPDATE users SET role = 'editor' WHERE id = ?", [admin.id]);
  let r = await req('/members/admin/import-members');
  record(r.status === 403, 'editors do not', `-> ${r.status}`);
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);

  r = await multipart('/members/admin/import-members/preview', { _csrf: csrfFrom(page.text), file: file('list.csv', Buffer.from(csv)) });
  record(r.status === 302, 'a CSV is accepted for checking', `-> ${r.status}`);
  page = await req('/members/admin/import-members');
  const t = page.text;
  record(/4 will be imported/.test(t), 'only the rows that pass are offered', (t.match(/\d+ will be imported/) || [''])[0]);
  record(t.includes('No email address.'), 'a row with no email fails');
  record(t.includes('looks like a typo for gmail.com'), 'a provider typo fails');
  record(t.includes('looks like two people'), 'two people in one name fails');
  record(t.includes('Same email as row 2'), 'a duplicate in the file fails, matching case-insensitively');
  record(t.includes('Already has an account'), 'an existing account fails');
  record(t.includes('contains a number'), 'a name with digits fails');
  record(t.includes('More than one address'), 'two addresses in one cell fail');
  record(t.includes('has a space in it'), 'an address with a space in it fails rather than being guessed at');
  record(t.includes('Dave Barnard') && t.includes('written as'), 'ALL CAPS and lower-case names are tidied');
  record(t.includes('Not included') && t.includes('Interested but not Active'), 'statuses that are not current members start unticked');
  record(t.includes('left blank'), 'an unrecognised phone or EAA number is flagged, not fatal');
  record(!Users.findByEmail(em('thom')), 'nothing is written before Import is pressed');
  record(/<td class="small muted">15<\/td>[\s\S]{0,400}After/.test(t), 'row numbers match the spreadsheet, blank rows included');
  record(t.includes('E-mail 1 - Value'), 'the sheet\'s own column headings are shown');

  // Include "Interested" too, through the status switch.
  page = await req(`/members/admin/import-members?filtered=1&status=${encodeURIComponent('Active - Dues Paid')}&status=${encodeURIComponent('Active Dues Pending')}&status=${encodeURIComponent('Interested but not Active')}`);
  record(/5 will be imported/.test(page.text), 'ticking another status adds its rows', (page.text.match(/\d+ will be imported/) || [''])[0]);

  const outboxBefore = get('SELECT COUNT(*) AS n FROM email_outbox').n;
  r = await req('/members/admin/import-members/commit', {
    method: 'POST',
    body: [['_csrf', csrfFrom(page.text)], ['filtered', '1'], ['status', 'Active - Dues Paid'], ['status', 'Active Dues Pending']],
  });
  const thom = Users.findByEmail(em('thom'));
  const dave = Users.findByEmail(em('dave'));
  record(r.status === 302 && thom && dave && Users.findByEmail(em('andy')) && Users.findByEmail(em('elihu')), 'Import creates the passing rows', `-> ${r.status}`);
  record(!Users.findByEmail(em('bob')) && !Users.findByEmail(em('calvin')) && !Users.findByEmail(em('droid')), 'and nothing else');
  record(thom?.status === 'pending' && thom?.role === 'member' && thom?.password_set_at == null, 'imported accounts have no password and the member role');
  record(dave?.first_name === 'Dave' && dave?.last_name === 'Barnard' && dave?.phone === '(518) 428-9002' && dave?.eaa_number === '829338', 'names, phone and EAA number are stored cleaned', JSON.stringify([dave?.first_name, dave?.last_name, dave?.phone, dave?.eaa_number]));
  record(thom?.phone === '(518) 728-6717', 'a +1 number is written the US way', thom?.phone);
  record(get('SELECT COUNT(*) AS n FROM email_outbox').n === outboxBefore, 'no invitations unless asked');
  page = await req('/members/admin/import-members');
  record(page.text.includes('Imported 4 members') && page.text.includes('Left out'), 'the result lists what was imported and what was left out');

  // The same file again: everyone is now a duplicate.
  r = await multipart('/members/admin/import-members/preview', { _csrf: csrfFrom(page.text), file: file('list.csv', Buffer.from(csv)) });
  page = await req('/members/admin/import-members');
  record(/0 will be imported/.test(page.text), 'uploading the same list again imports nobody twice');
  await req('/members/admin/import-members/discard', { method: 'POST', body: { _csrf: csrfFrom(page.text) } });

  // .xlsx, as Google Sheets downloads it, with invitations.
  const zip = (files) => {
    const locals = [];
    const centrals = [];
    let offset = 0;
    for (const [name, text] of Object.entries(files)) {
      const raw = Buffer.from(text);
      const data = zlib.deflateRawSync(raw);
      const nameBuf = Buffer.from(name);
      const crc = zlib.crc32(raw);
      const local = Buffer.alloc(30);
      local.writeUInt32LE(0x04034b50, 0); local.writeUInt16LE(20, 4); local.writeUInt16LE(8, 8);
      local.writeUInt32LE(crc, 14); local.writeUInt32LE(data.length, 18); local.writeUInt32LE(raw.length, 22); local.writeUInt16LE(nameBuf.length, 26);
      const central = Buffer.alloc(46);
      central.writeUInt32LE(0x02014b50, 0); central.writeUInt16LE(20, 4); central.writeUInt16LE(20, 6); central.writeUInt16LE(8, 10);
      central.writeUInt32LE(crc, 16); central.writeUInt32LE(data.length, 20); central.writeUInt32LE(raw.length, 24); central.writeUInt16LE(nameBuf.length, 28);
      central.writeUInt32LE(offset, 42);
      locals.push(local, nameBuf, data);
      centrals.push(central, nameBuf);
      offset += local.length + nameBuf.length + data.length;
    }
    const cd = Buffer.concat(centrals);
    const end = Buffer.alloc(22);
    end.writeUInt32LE(0x06054b50, 0); end.writeUInt16LE(Object.keys(files).length, 8); end.writeUInt16LE(Object.keys(files).length, 10);
    end.writeUInt32LE(cd.length, 12); end.writeUInt32LE(offset, 16);
    return Buffer.concat([...locals, cd, end]);
  };
  const strings = ['Status', 'First Name', 'Last Name', 'E-mail 1 - Value', 'EAA #', 'Active - Dues Paid', 'Gerard', 'Calamari', em('gerard')];
  const s = (i) => `<c t="s"><v>${i}</v></c>`;
  const xlsx = zip({
    'xl/workbook.xml': '<workbook><sheets><sheet name="contacts (4)" sheetId="1" r:id="rId1"/></sheets></workbook>',
    'xl/_rels/workbook.xml.rels': '<Relationships><Relationship Id="rId1" Target="worksheets/sheet1.xml"/></Relationships>',
    'xl/sharedStrings.xml': `<sst>${strings.map((x) => `<si><t>${x.replace(/&/g, '&amp;')}</t></si>`).join('')}</sst>`,
    'xl/worksheets/sheet1.xml': `<worksheet><sheetData><row r="1">${s(0)}${s(1)}${s(2)}${s(3)}${s(4)}</row>`
      + `<row r="2">${s(5)}${s(6)}${s(7)}${s(8)}<c r="E2"><v>1420544</v></c></row>`
      + `<row r="3"><c r="A3" t="s"><v>5</v></c><c r="B3" t="inlineStr"><is><t>Andrew</t></is></c><c r="C3" t="inlineStr"><is><t>Jerabek</t></is></c><c r="D3" t="inlineStr"><is><t>${em('andrew')}</t></is></c></row>`
      + '</sheetData></worksheet>',
  });
  page = await req('/members/admin/import-members');
  r = await multipart('/members/admin/import-members/preview', { _csrf: csrfFrom(page.text), file: file('EAA 1699 contact list.xlsx', xlsx, 'application/vnd.openxmlformats-officedocument.spreadsheetml.sheet') });
  page = await req('/members/admin/import-members');
  record(r.status === 302 && /2 will be imported/.test(page.text), 'an .xlsx workbook is read (shared and inline strings)', (page.text.match(/\d+ will be imported/) || [r.status])[0]);
  r = await req('/members/admin/import-members/commit', { method: 'POST', body: [['_csrf', csrfFrom(page.text)], ['filtered', '1'], ['status', 'Active - Dues Paid'], ['invite', '1']] });
  const gerard = Users.findByEmail(em('gerard'));
  record(gerard?.eaa_number === '1420544' && Users.findByEmail(em('andrew')), 'its rows are imported');
  record(get("SELECT COUNT(*) AS n FROM email_outbox WHERE to_addr IN (?, ?)", [em('gerard'), em('andrew')]).n === 2, 'with an invitation each when asked');

  r = await req('/members/admin/import-members/sample.xlsx');
  record(r.status === 200 && r.res.headers.get('content-type').includes('spreadsheetml'), 'the sample workbook downloads');
  page = await req('/members/admin/import-members');
  r = await multipart('/members/admin/import-members/preview', { _csrf: csrfFrom(page.text), file: file('old.xls', Buffer.concat([Buffer.from([0xd0, 0xcf, 0x11, 0xe0]), Buffer.alloc(64)])) });
  page = await req('/members/admin/import-members');
  record(page.text.includes('old-style .xls'), 'an old .xls is refused with a way forward');
  r = await multipart('/members/admin/import-members/preview', { _csrf: csrfFrom(page.text), file: file('x.csv', Buffer.from('Name,Phone\nBob,1\n')) });
  page = await req('/members/admin/import-members');
  record(page.text.includes('Could not find the heading row'), 'a sheet without the headings is refused');

  for (const n of ['thom', 'dave', 'andy', 'elihu', 'gerard', 'andrew']) {
    run('DELETE FROM email_outbox WHERE to_addr = ?', [em(n)]);
    run('DELETE FROM invites WHERE email = ?', [em(n)]);
    run('DELETE FROM users WHERE email = ?', [em(n)]);
  }
}

console.log('\nFly-outs calendar');
{
  const stamp = Date.now();
  const future = toLocalDateInput(new Date(Date.now() + 20 * 86_400_000));
  let page = await req('/members/flyins');
  record(page.status === 200, 'members can open the fly-outs calendar', `-> ${page.status}`);
  const nav = await req('/members');
  record(nav.text.includes('/members/flyins"'), 'it is on the members bar');

  // The typed-time reader shared by the browser and the server.
  const pt = (t) => parseTime(t);
  record(pt('7pm').value === '19:00' && pt('7:30 p.m.').value === '19:30' && pt('0930').value === '09:30' && pt('19:30').value === '19:30' && pt('noon').value === '12:00' && pt('12am').value === '00:00', 'typed times read as people write them');
  record(pt('7').ambiguous && !pt('13pm').ok && !pt('7:75').ok && !pt('24:00').ok && !pt('soon').ok && pt('').empty, 'ambiguous or impossible times are questioned');
  const mjs = await req('/assets/js/time-text.mjs');
  record(mjs.status === 200 && /javascript/.test(mjs.res.headers.get('content-type') || ''), 'the time helper is served as JavaScript', mjs.res.headers.get('content-type'));

  page = await req('/members/flyins/new');
  const title = `Smoke breakfast run ${stamp}`;
  let r = await req('/members/flyins', { method: 'POST', body: { _csrf: csrfFrom(page.text), title, date: future, time: '8:30 am', airport: 'ksch', location: 'Meet at the club hangar', url: '', details: 'Two seats free' } });
  const ev = get('SELECT * FROM flyin_events WHERE title = ?', [title]);
  record(r.status === 302 && ev?.source === 'member' && ev.airport === 'KSCH', 'a member can post a trip', `-> ${r.status}`);
  record(toLocalInput(ev.starts_at) === `${future}T08:30`, 'its time is chapter time', toLocalInput(ev.starts_at));
  record(get('SELECT 1 AS x FROM flyin_interest WHERE event_id = ? AND user_id = ?', [ev.id, admin.id]), 'whoever posts it is down as going');
  r = await req('/members/flyins', { method: 'POST', body: { _csrf: csrfFrom(page.text), title: 'x', date: 'nope', airport: 'TOOLONG' } });
  record(r.status === 400, 'a bad trip is refused with the form', `-> ${r.status}`);

  page = await req('/members/flyins');
  record(page.text.includes(title) && page.text.includes("I&#39;m in"), 'it is on the calendar, showing you are in');
  r = await req(`/members/flyins/${ev.id}/interest`, { method: 'POST', body: { _csrf: csrfFrom(page.text), from: 'list' } });
  record(r.status === 302 && !get('SELECT 1 AS x FROM flyin_interest WHERE event_id = ? AND user_id = ?', [ev.id, admin.id]), '"I\'d go" toggles off');
  record(!(r.res.headers.get('location') ?? '').includes('#'), '"I\'d go" does not send you to an anchor, so the page does not jump', `-> ${r.res.headers.get('location')}`);
  const goForms = [...page.text.matchAll(/<form[^>]*\/interest"[^>]*>/g)].map((m) => m[0]);
  record(goForms.length > 0 && goForms.every((f) => f.includes('data-keep-scroll')), '"I\'d go" forms keep your scroll position', `${goForms.length} forms`);
  r = await req(`/members/flyins/${ev.id}/interest`, { method: 'POST', body: { _csrf: csrfFrom(page.text), from: 'list', show: 'member' } });
  record((r.res.headers.get('location') ?? '').endsWith('/members/flyins?show=member'), '"I\'d go" from a filtered list goes back to that same view', `-> ${r.res.headers.get('location')}`);

  r = await req(`/members/flyins/${ev.id}/comments`, { method: 'POST', body: { _csrf: csrfFrom(page.text), from: 'list', body: 'Who is in? <script>alert(1)</script>' } });
  record(r.status === 302 && /chat=\d+/.test(r.res.headers.get('location') || ''), 'a chat message from the calendar returns to it with the chat open');
  await req(`/members/flyins/${ev.id}/comments`, { method: 'POST', body: { _csrf: csrfFrom(page.text), body: 'Me too' } });
  page = await req(`/members/flyins?chat=${ev.id}`);
  const card = page.text.slice(page.text.indexOf(`id="flyin-${ev.id}"`));
  record(/<summary>\s*Chat\s*<span class="nav-badge"[^>]*>2<\/span>/.test(card), 'the chat shows a badge with the number of messages');
  record(/<details class="flyin-chat" open>/.test(card), 'and opens when you came from it');
  record(!page.text.includes('<script>alert(1)</script>') && page.text.includes('&lt;script&gt;'), 'messages are plain text');
  r = await req(`/members/flyins/${ev.id}/comments`, { method: 'POST', body: { _csrf: csrfFrom(page.text), body: '   ' } });
  record(get('SELECT COUNT(*) AS n FROM flyin_comments WHERE event_id = ?', [ev.id]).n === 2, 'an empty message is refused');

  const detail = await req(`/members/flyins/${ev.id}`);
  record(detail.status === 200 && detail.text.includes('1 would go') && detail.text.includes('Two seats free'), 'the trip page shows who is going and the details');
  const editForm = await req(`/members/flyins/${ev.id}/edit`);
  record(editForm.status === 200 && editForm.text.includes(`value="${future}"`) && editForm.text.includes('value="8:30 AM"') && editForm.text.includes('data-time-field'), 'the edit form shows the trip in chapter time, as typed text');
  r = await req(`/members/flyins/${ev.id}/edit`, { method: 'POST', body: { _csrf: csrfFrom(editForm.text), title, date: future, time: '7', airport: 'KSCH', details: 'Two seats free' } });
  record(r.status === 400 && /Morning or evening/.test(r.text), 'a time with no am or pm is sent back with a question', `-> ${r.status}`);
  r = await req(`/members/flyins/${ev.id}/edit`, { method: 'POST', body: { _csrf: csrfFrom(editForm.text), title, date: future, time: '', airport: 'KSCH', details: 'Two seats free' } });
  record(r.status === 302 && Flyins.getEvent(ev.id).all_day === 1, 'and saving with no time makes it a whole-day plan');

  // Somebody else's trip: a member cannot change it; an editor can.
  const other = Users.createUser({ email: `smoke.fly.${stamp}@example.com`, firstName: 'Fly', lastName: 'Er', role: 'member', status: 'active' });
  const otherId = Flyins.createEvent({ title: `Smoke other ${stamp}`, starts_at: new Date(Date.now() + 9 * 86_400_000).toISOString(), ends_at: null, all_day: true, airport: null, location: null, url: null, details: null }, other);
  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  r = await req(`/members/flyins/${otherId}/delete`, { method: 'POST', body: { _csrf: csrfFrom(detail.text) } });
  record(r.status === 403 && Flyins.getEvent(otherId), "a member cannot delete someone else's trip", `-> ${r.status}`);
  const theirComment = get('SELECT id FROM flyin_comments WHERE event_id = ? LIMIT 1', [ev.id]).id;
  run('UPDATE flyin_comments SET user_id = ? WHERE id = ?', [other.id, theirComment]);
  r = await req(`/members/flyins/${ev.id}/comments/${theirComment}/delete`, { method: 'POST', body: { _csrf: csrfFrom(detail.text) } });
  record(r.status === 403, "nor someone else's message", `-> ${r.status}`);
  r = await req('/members/flyins/feeds');
  record(r.status === 403, 'nor manage feeds', `-> ${r.status}`);
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
  r = await req(`/members/flyins/${otherId}/delete`, { method: 'POST', body: { _csrf: csrfFrom(detail.text) } });
  record(r.status === 302 && !Flyins.getEvent(otherId), 'an editor or admin can');

  // Feeds.
  page = await req('/members/flyins/feeds');
  record(page.status === 200, 'editors can open the feeds page', `-> ${page.status}`);
  r = await req('/members/flyins/feeds', { method: 'POST', body: { _csrf: csrfFrom(page.text), name: 'Inside', url: 'http://127.0.0.1:3000/events/calendar.ics' } });
  record(r.status === 400 && r.text.includes('private network'), 'a feed address inside the server network is refused');
  r = await req('/members/flyins/feeds', { method: 'POST', body: { _csrf: csrfFrom(page.text), name: 'Bad', url: 'file:///etc/passwd' } });
  record(r.status === 400, 'so is a non-web address');

  const ics = [
    'BEGIN:VCALENDAR', 'VERSION:2.0',
    'BEGIN:VEVENT', 'UID:a@x', `DTSTART;VALUE=DATE:${future.replace(/-/g, '')}`, 'SUMMARY:Pancake breakfast fly-in (KSCH)', 'LOCATION:Schenectady', 'DESCRIPTION:Line one\\nLine two\\, with comma', 'URL:https://example.org/e', 'END:VEVENT',
    'BEGIN:VEVENT', 'UID:b@x', `DTSTART;TZID=America/Chicago:${future.replace(/-/g, '')}T090000`, 'SUMMARY:Open house and fly-in', 'END:VEVENT',
    'BEGIN:VEVENT', 'UID:c@x', `DTSTART:${future.replace(/-/g, '')}T140000Z`, 'SUMMARY:Board meeting', 'END:VEVENT',
    'BEGIN:VEVENT', 'UID:d@x', 'DTSTART:20200101T140000Z', 'SUMMARY:Old fly-in', 'END:VEVENT',
    'BEGIN:VEVENT', 'UID:e@x', `DTSTART:${future.replace(/-/g, '')}T140000Z`, 'STATUS:CANCELLED', 'SUMMARY:Cancelled fly-in', 'END:VEVENT',
    'BEGIN:VEVENT', 'UID:f@x', `DTSTART;VALUE=DATE:${future.replace(/-/g, '')}`, 'SUMMARY:A very long fly-in', '  name folded', 'END:VEVENT',
    'END:VCALENDAR',
  ].join('\r\n');
  const farIcs = [
    'BEGIN:VCALENDAR',
    'BEGIN:VEVENT', 'UID:g@x', `DTSTART;VALUE=DATE:${future.replace(/-/g, '')}`, 'SUMMARY:Breakfast fly-in (KAGC)', 'END:VEVENT',
    'BEGIN:VEVENT', 'UID:h@x', `DTSTART;VALUE=DATE:${future.replace(/-/g, '')}`, 'SUMMARY:AirVenture fly-in', 'LOCATION:Oshkosh\\, WI', 'END:VEVENT',
    'BEGIN:VEVENT', 'UID:i@x', `DTSTART;VALUE=DATE:${future.replace(/-/g, '')}`, 'SUMMARY:Pancake fly-in', 'LOCATION:Saratoga Springs\\, New York', 'END:VEVENT',
    'END:VCALENDAR',
  ].join('\r\n');
  const found = FlyinFeeds.eventsFromIcs(ics, { keywords: 'fly-in, pancake' });
  record(found.length === 3 && found.map((e) => e.uid).join() === 'a@x,b@x,f@x', 'the feed reader keeps upcoming, matching, not-cancelled events', found.map((e) => e.uid).join());
  record(found[0].all_day && toLocalDateInput(found[0].starts_at) === future && found[0].airport === 'KSCH' && found[0].details === 'Line one\nLine two, with comma', 'all-day dates, airport codes and escaped text are read');
  record(toLocalInput(found[1].starts_at) === `${future}T10:00`, 'a time in another zone is converted (9:00 Central is 10:00 Eastern)', toLocalInput(found[1].starts_at));
  record(found[2].title === 'A very long fly-in name folded', 'folded lines are joined', found[2].title);

  // The distance limit (200 miles by default).
  const placed = FlyinFeeds.placeEvents([...found, ...FlyinFeeds.eventsFromIcs(farIcs)]);
  const byUid = Object.fromEntries(placed.kept.map((e) => [e.uid, e]));
  record(byUid['a@x']?.airport === 'KSCH' && byUid['a@x'].distance_mi > 15 && byUid['a@x'].distance_mi < 30, 'an event at KSCH is placed about 21 miles from 4B0', JSON.stringify(byUid['a@x']?.distance_mi));
  record(byUid['i@x']?.airport === '5B2' && !byUid['i@x'].unplaced, 'a town and state is placed at its airport (Saratoga Springs, New York -> 5B2)');
  record(!byUid['g@x'] && !byUid['h@x'] && placed.far === 2, 'events over 200 miles away (KAGC, Oshkosh WI) are left out', `far=${placed.far}`);
  record(byUid['b@x']?.unplaced === true && placed.unplaced >= 1, 'an event with no airport or town is kept but marked unplaced');
  // Town and state written into the title, as many club calendars do.
  const titled = FlyinFeeds.placeEvents([
    { uid: 't1', title: 'SC Breakfast Club - Greenville, SC', location: 'KGMU airport', starts_at: new Date().toISOString() },
    { uid: 't2', title: 'Fly-in breakfast | Saratoga Springs, NY', location: '', starts_at: new Date().toISOString() },
    { uid: 't3', title: 'Pancakes - OK to bring the kids', location: '', starts_at: new Date().toISOString() },
  ]);
  const tUid = Object.fromEntries(titled.kept.map((e) => [e.uid, e]));
  record(titled.far === 1 && !tUid.t1, 'a far town and state in the title is left out (Greenville, SC)');
  record(tUid.t2?.airport === '5B2' && !tUid.t2.unplaced, 'a near town and state in the title is placed (Saratoga Springs, NY -> 5B2)');
  record(tUid.t3?.unplaced === true, 'a capitalised word in a title is not taken for a state');

  const feedId = Number(run("INSERT INTO flyin_feeds (name, url, created_at) VALUES ('Smoke feed', ?, ?)", [`https://example.org/smoke-${stamp}.ics`, new Date().toISOString()]).lastInsertRowid);
  const toStore = placed.kept.filter((e) => ['a@x', 'b@x', 'f@x'].includes(e.uid)).map((e) => ({ ...e, unplaced: false }));
  for (const e of toStore) Flyins.upsertFromFeed(feedId, e);
  for (const e of toStore) Flyins.upsertFromFeed(feedId, e);
  record(get('SELECT COUNT(*) AS n FROM flyin_events WHERE feed_id = ?', [feedId]).n === 3, 'reading a feed twice does not duplicate its events');
  const fa = get("SELECT id FROM flyin_events WHERE feed_id = ? AND external_uid = 'a@x'", [feedId]).id;
  Flyins.setHidden(fa, true);
  Flyins.upsertFromFeed(feedId, toStore[0]);
  record(Flyins.getEvent(fa).hidden === 1, 'a hidden event stays hidden after the next read');
  const unplacedEv = { ...byUid['b@x'], uid: 'u@x' };
  Flyins.upsertFromFeed(feedId, unplacedEv);
  let u = get("SELECT * FROM flyin_events WHERE feed_id = ? AND external_uid = 'u@x'", [feedId]);
  record(u.hidden === 1 && u.hide_reason === 'unplaced', 'an unplaced event arrives hidden for an editor to check');
  page = await req('/members/flyins/feeds');
  record(page.text.includes('Could not be placed'), 'the feeds page lists it');
  Flyins.upsertFromFeed(feedId, { ...unplacedEv, unplaced: false, airport: 'KSCH', distance_mi: 21 });
  u = get("SELECT * FROM flyin_events WHERE feed_id = ? AND external_uid = 'u@x'", [feedId]);
  record(u.hidden === 0 && u.hide_reason === null && u.distance_mi === 21, 'and shows itself once a later read can place it');
  run("DELETE FROM flyin_events WHERE id = ?", [u.id]);
  Flyins.addComment(get("SELECT id FROM flyin_events WHERE feed_id = ? AND external_uid = 'b@x'", [feedId]).id, admin.id, 'keep me');
  const removed = Flyins.pruneFeed(feedId, new Set(['a@x']));
  record(removed === 1 && get("SELECT id FROM flyin_events WHERE feed_id = ? AND external_uid = 'b@x'", [feedId]), 'events gone from the feed are removed, unless members are talking about them');
  page = await req('/members/flyins?show=feed');
  record(page.text.includes('From Smoke feed') && !page.text.includes('Pancake breakfast fly-in'), 'feed events show their source; hidden ones do not show');
  const tripDistance = get('SELECT distance_mi FROM flyin_events WHERE id = ?', [ev.id])?.distance_mi;
  const all_ = await req('/members/flyins');
  record(tripDistance > 15 && tripDistance < 30 && /\d+ mi \(\d+ nm\) from 4B0/.test(all_.text), 'a member trip to KSCH shows its distance from 4B0', String(tripDistance));

  // The weekly gate.
  run("INSERT INTO app_state (key, value, updated_at) VALUES ('flyin_feeds_last_run', ?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value", [new Date().toISOString(), new Date().toISOString()]);
  record((await FlyinFeeds.runFlyinFeeds()) === null, 'feeds are read at most once a week');
  run("DELETE FROM app_state WHERE key = 'flyin_feeds_last_run'");

  run('DELETE FROM flyin_feeds WHERE id = ?', [feedId]);
  record(!get('SELECT id FROM flyin_events WHERE feed_id = ?', [feedId]), 'removing a feed removes its events');
  Flyins.deleteEvent(ev.id);
  run('DELETE FROM users WHERE id = ?', [other.id]);
}

console.log('\nFly-outs list import');
{
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
  const stamp = Date.now();
  const day = (offset) => toLocalDateInput(new Date(Date.now() + offset * 86_400_000).toISOString());
  const mine = () => all('SELECT * FROM flyin_events WHERE title LIKE ? ORDER BY id', [`%${stamp}%`]);

  run("UPDATE users SET role = 'member' WHERE id = ?", [admin.id]);
  let page = await req('/members/flyins/import');
  record(page.status === 403, 'a member cannot import a list', `-> ${page.status}`);
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);

  page = await req('/members/flyins/import');
  record(page.status === 200 && page.text.includes(`${config.flyins.radiusMiles} statute miles`) && page.text.includes('date,time,end_date,title,airport,town,state,link,details') && /data-copy="#assistant-prompt"/.test(page.text),
    'the import page gives a ready-made prompt for an AI assistant, with the radius and columns');
  record(page.text.includes(`between ${day(0)} and`), "the prompt's dates start today");

  const reply = [
    "Sure! Here's what I found:",
    '```csv',
    'date,time,end_date,title,airport,town,state,link,details',
    `${day(40)},8:00 am,,Smoke pancakes ${stamp},KSCH,Schenectady,NY,https://example.org/p,"Pancakes, then planes"`,
    `${day(40)},8am,,Smoke Pancakes ${stamp},KSCH,Schenectady,NY,https://example.org/p,again`,
    `${day(50)},,,Smoke open house ${stamp},,Saratoga Springs,NY,https://example.org/o,`,
    `${day(60)},,,Smoke far ${stamp},KGMU,Greenville,SC,https://example.org/f,`,
    `${day(-40)},,,Smoke past ${stamp},KSCH,Schenectady,NY,https://example.org/x,`,
    `${day(70)},9:30 am,,Smoke mystery ${stamp},KZZZ,,,javascript:alert(1),`,
    '```',
    'Want more?',
  ].join('\n');
  let r = await multipart('/members/flyins/import/preview', { _csrf: csrfFrom(page.text), list: reply });
  record(r.status === 302, 'a pasted reply is checked', `-> ${r.status}`);
  page = await req('/members/flyins/import');
  record(/2 to add/.test(page.text) && /1 could not be placed/.test(page.text) && /3 left out/.test(page.text), 'the preview finds the list inside the reply and counts 2 to add, 1 to check, 3 left out');
  record(page.text.includes('Same event as an earlier line') && page.text.includes(`In SC, over ${config.flyins.radiusMiles} miles away.`) && page.text.includes('Already happened.') && page.text.includes('Link ignored'),
    'and says why each one is left out');
  record(mine().length === 0, 'nothing is added by checking');

  r = await req('/members/flyins/import/add', { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  let added = mine();
  record(r.status === 302 && added.length === 2 && added.every((e) => e.source === 'list'), 'Add puts only the passing events on the calendar, marked as from a list', `-> ${r.status}, ${added.length}`);
  const pancakes = added.find((e) => e.title.startsWith('Smoke pancakes'));
  record(pancakes?.airport === 'KSCH' && pancakes.distance_mi === 21 && toLocalInput(pancakes.starts_at) === `${day(40)}T08:00` && pancakes.all_day === 0 && pancakes.details === 'Pancakes, then planes',
    'times are chapter time, distances come from the site\'s own table');
  record(added.find((e) => e.title.startsWith('Smoke open house'))?.airport === '5B2', 'a town and state is placed at its airport (Saratoga Springs -> 5B2)');
  record(!get('SELECT 1 AS x FROM flyin_interest WHERE event_id IN (' + added.map((e) => e.id).join(',') + ')'), 'nobody is marked as going');

  page = await req('/members/flyins/import');
  r = await multipart('/members/flyins/import/preview', { _csrf: csrfFrom(page.text), list: reply });
  page = await req('/members/flyins/import');
  record(/0 to add/.test(page.text) && page.text.includes('Already on the calendar'), 'importing the same list again adds nothing: they are already on the calendar');
  r = await req('/members/flyins/import/add', { method: 'POST', body: { _csrf: csrfFrom(page.text), include_unplaced: '1' } });
  added = mine();
  const mystery = added.find((e) => e.title.startsWith('Smoke mystery'));
  record(added.length === 3 && mystery && mystery.distance_mi === null && mystery.url === null, 'ticking the box also adds one that could not be placed, without its unsafe link');

  const cal = await req('/members/flyins?show=feed');
  record(cal.text.includes(`Smoke pancakes ${stamp}`) && cal.text.includes('Found online'), 'imported events show under "Found online"');
  const edit = await req(`/members/flyins/${pancakes.id}/edit`);
  record(edit.status === 200 && edit.text.includes('Edit event'), 'an editor can edit an imported event');

  // An .ics file works too, and a list with no heading line is refused.
  page = await req('/members/flyins/import');
  const ics = ['BEGIN:VCALENDAR', 'VERSION:2.0', 'BEGIN:VEVENT', `UID:smoke-${stamp}@x`, `DTSTART;VALUE=DATE:${day(80).replace(/-/g, '')}`, `SUMMARY:Smoke ics fly-in ${stamp}`, 'LOCATION:Saratoga Springs\\, NY', 'END:VEVENT', 'END:VCALENDAR', ''].join('\r\n');
  r = await multipart('/members/flyins/import/preview', { _csrf: csrfFrom(page.text), list: '', file: { blob: new Blob([ics], { type: 'text/calendar' }), name: 'found.ics' } });
  page = await req('/members/flyins/import');
  record(page.text.includes('Checked: found.ics') && /1 to add/.test(page.text), 'an .ics file can be imported', `-> ${r.status}`);
  r = await req('/members/flyins/import/discard', { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  page = await req('/members/flyins/import');
  record(!page.text.includes('id="preview"') && mine().length === 3, 'Start again discards the checked list without adding it');
  r = await multipart('/members/flyins/import/preview', { _csrf: csrfFrom(page.text), list: 'Sorry, I could not find any events.' });
  page = await req('/members/flyins/import');
  record(page.text.includes('No heading line found'), 'a reply with no list in it is refused with a reason');

  run('DELETE FROM flyin_events WHERE title LIKE ?', [`%${stamp}%`]);
  record(mine().length === 0, 'the imported test events are removed');
}

console.log('\nFly-outs: weather, add to calendar, dashboard, API');
{
  run("UPDATE users SET role = 'admin' WHERE id = ?", [admin.id]);
  const stamp = Date.now();
  const day = (offset) => toLocalDateInput(new Date(Date.now() + offset * 86_400_000).toISOString());
  const mk = (title, extra = {}) => Flyins.createEvent({ title: `${title} ${stamp}`, starts_at: parseLocal(`${day(5)}T08:30`).toISOString(), ends_at: null, all_day: false, airport: 'KSCH', location: null, url: null, details: null, distance_mi: 21, ...extra }, admin);
  const timed = mk('Smoke wx timed');
  const allDay = mk('Smoke wx allday', { airport: '5B2', all_day: true, starts_at: parseLocal(day(6)).toISOString(), distance_mi: 34 });

  let page = await req(`/members/flyins/${timed}`);
  record(page.text.includes('https://aviationweather.gov/data/metar/?ids=KALB,KSCH&amp;taf=1') && /KSCH on the field/.test(page.text), 'a fly-out links to METARs and TAFs for departure (KALB) and the field');
  page = await req(`/members/flyins/${allDay}`);
  record(/ids=KSCH,KALB&amp;taf=1/.test(page.text) && /KSCH 14 mi away/.test(page.text), 'a field whose weather is not online links to the nearest stations that report (5B2 -> KSCH, KALB)');
  record(/AWOS-3<\/strong> <strong>132\.025<\/strong>/.test(page.text) && page.text.includes('href="tel:+15188849289"') && page.text.includes('Radio and phone only'),
    "and shows the field's own AWOS (5B2: AWOS-3 132.025, phone) as radio and phone only");
  const schPage = await req(`/members/flyins/${timed}`);
  record(/AWOS-3<\/strong> <strong>119\.275<\/strong>/.test(schPage.text) && !schPage.text.includes('Radio and phone only'), 'a field whose AWOS is online (KSCH) shows it without that note');
  record(page.text.includes(`/members/flyins/${allDay}/calendar.ics`) && page.text.includes('https://calendar.google.com/calendar/render?action=TEMPLATE'), 'a fly-out has Add to calendar and Google Calendar');
  const cal = await req('/members/flyins');
  record(/aviationweather\.gov[^"]*"[^>]*>Weather<\/a>/.test(cal.text), 'the calendar shows a Weather link on each card');

  let ics = await req(`/members/flyins/${allDay}/calendar.ics`);
  record(ics.text.replace(/\r\n /g, '').includes('On-field AWOS-3 132.025\\, phone 518-884-9289'), 'the calendar entry carries the AWOS frequency and phone');
  record(ics.status === 200 && /text\/calendar/.test(ics.res.headers.get('content-type') || '') && ics.text.includes(`DTSTART;VALUE=DATE:${day(6).replace(/-/g, '')}`) && ics.text.includes('aviationweather.gov'),
    'an all-day fly-out downloads as a date in chapter time, with the weather link');
  ics = await req(`/members/flyins/${timed}/calendar.ics`);
  const start = parseLocal(`${day(5)}T08:30`).toISOString().replace(/[-:]/g, '').replace(/\.\d{3}/, '');
  record(ics.text.includes(`DTSTART:${start}`) && /DTEND:\d{8}T\d{6}Z/.test(ics.text), 'a timed one downloads at its time (UTC), with an end');

  const dash = await req('/members');
  const box = dash.text.slice(dash.text.indexOf('<h3>Coming up</h3>'), dash.text.indexOf('<h3>Coming up</h3>') + 6000);
  record(box.includes(`Smoke wx timed ${stamp}`) && /Fly-out<\/span>/.test(box) && /You&#39;re in|You're in/.test(box), 'the dashboard\'s Coming up box lists fly-outs, marked Fly-out (and You\'re in)');

  const editForm = await req(`/members/flyins/${timed}/edit`);
  record(/class="when-row"[\s\S]*?id="date"[\s\S]*?class="field field-time"[\s\S]*?data-time-field/.test(editForm.text), 'the trip form puts the date and a narrow typed time side by side');

  // API keys and the API.
  page = await req('/members/admin/api-keys');
  record(page.status === 200 && page.text.includes('/api/fly-ins'), 'admins have an API keys page with the endpoint docs');
  let r = await req('/members/admin/api-keys', { method: 'POST', body: { _csrf: csrfFrom(page.text), name: `Smoke assistant ${stamp}` } });
  const key = r.text.match(/id="new-key"[^>]*value="(eaa1699_[A-Za-z0-9_-]+)"/)?.[1];
  record(r.status === 200 && key && !get('SELECT 1 AS x FROM api_keys WHERE key_hash = ?', [key]), 'a new key is shown once and only its hash is stored');
  const API = `${BASE}/api/fly-ins`;
  const call = async (method, path = '', body, headers = {}) => {
    const res = await fetch(`${API}${path}`, { method, headers: { ...(body ? { 'content-type': 'application/json' } : {}), ...headers }, body: body ? JSON.stringify(body) : undefined });
    return { status: res.status, json: res.status === 204 ? null : await res.json().catch(() => null) };
  };
  const auth = { authorization: `Bearer ${key}` };
  r = await call('GET');
  record(r.status === 401, 'the API refuses a request with no key', `-> ${r.status}`);
  r = await call('POST', '', { title: `Smoke API breakfast ${stamp}`, date: day(30), time: '8:00 am', airport: 'KSCH', link: 'https://example.org/api', distance: 999 }, auth);
  const apiId = r.json?.id;
  const stored = apiId && Flyins.getEvent(apiId);
  record(r.status === 201 && r.json.status === 'added' && r.json.distance_mi === 21 && stored?.source === 'list' && stored.created_by === null && stored.api_key_name === `Smoke assistant ${stamp}`,
    'POST adds a fly-in as found online, not as any member, with the site\'s own distance', `-> ${r.status}`);
  r = await call('POST', '', { title: `Smoke API breakfast ${stamp}`, date: day(30), airport: 'KSCH', link: 'https://example.org/api' }, { 'x-api-key': key });
  record(r.status === 200 && r.json.status === 'duplicate' && r.json.id === apiId, 'posting it again is reported as a duplicate, with its id (X-API-Key works too)');
  r = await call('POST', '', { title: `Smoke API mystery ${stamp}`, date: day(31), airport: 'KZZZ', link: 'https://example.org/m' }, auth);
  record(r.status === 202 && r.json.status === 'held' && Flyins.getEvent(r.json.id)?.hide_reason === 'unplaced', 'one the site cannot place is held, hidden, for an editor');
  r = await call('POST', '', { title: 'Smoke far', date: day(32), airport: 'KOSH', town: 'Oshkosh', state: 'WI', link: 'https://example.org/f' }, auth);
  record(r.status === 422 && r.json.status === 'rejected' && new RegExp(`over ${config.flyins.radiusMiles} miles`).test(r.json.error), 'one too far away is refused with the reason');
  r = await call('POST', '', { title: 'Smoke' }, auth);
  record(r.status === 422 && r.json.errors?.date && r.json.errors?.link, 'missing fields are named');
  r = await call('GET', `?from=${day(29)}&to=${day(31)}`, null, auth);
  record(r.status === 200 && r.json.events.some((e) => e.id === apiId && e.added_by_this_key && e.source === 'found_online'), 'GET lists what is on the calendar, to skip duplicates');
  const detail = await req(`/members/flyins/${apiId}`);
  record(detail.text.includes(`posted through the API by &quot;Smoke assistant ${stamp}&quot;`) || detail.text.includes(`posted through the API by "Smoke assistant ${stamp}"`), 'editors see which key added it');
  r = await call('DELETE', `/${timed}`, null, auth);
  record(r.status === 403, 'a key cannot delete what it did not add');
  r = await call('DELETE', `/${apiId}`, null, auth);
  record(r.status === 204 && !Flyins.getEvent(apiId), 'a key can take back what it added');

  // API enhancements (Dec 2026): PATCH, /check, ?airport=, held events, the limit setting.
  const other = ApiKeys.createKey(`Smoke other key ${stamp}`, null);
  const otherAuth = { authorization: `Bearer ${other.key}` };
  const limit = config.flyins.radiusMiles;
  r = await (await fetch(`${BASE}/api/openapi.json`)).json().catch(() => null);
  record(r?.openapi === '3.1.0' && r.paths?.['/fly-ins/{id}']?.patch && r.paths?.['/fly-ins/check'], 'the API describes itself at /api/openapi.json, without a key');
  r = await call('POST', '', { title: `Smoke Delanson breakfast ${stamp}`, date: day(45), time: '8:00 am', airport: '4B1', link: 'https://example.org/d' }, auth);
  const dId = r.json?.id;
  const dUrl = r.json?.page_url;
  r = await call('PATCH', `/${dId}`, { time: '8:30 am', details: 'Pancakes 8 to 11' }, auth);
  const back = await call('GET', `/${dId}`, null, auth);
  record(r.status === 200 && r.json.status === 'updated' && r.json.id === dId && r.json.page_url === dUrl && r.json.event?.time === '08:30' && back.json?.time === '08:30' && back.json.details === 'Pancakes 8 to 11' && back.json.distance_mi === 20,
    'PATCH changes the time and details, keeping the id, page and distance', `-> ${r.status} ${JSON.stringify(r.json).slice(0, 120)}`);
  r = await call('PATCH', `/${dId}`, { time: '9:00 am' }, otherAuth);
  record(r.status === 403 && (await call('GET', `/${dId}`, null, auth)).json.time === '08:30', 'PATCH refuses another key\'s event (403), unchanged');
  r = await call('PATCH', `/${dId}`, { airport: 'KPIT' }, auth);
  record(r.status === 422 && r.json.status === 'rejected' && /over the \d+-mile limit/.test(r.json.error) && Flyins.getEvent(dId).airport === '4B1', 'PATCH to an airport over the limit (KPIT) is rejected, unchanged');
  r = await call('PATCH', `/${dId}`, { date: '2020-01-01' }, auth);
  record(r.status === 422 && r.json.status === 'invalid', 'PATCH to a past date is invalid');
  r = await call('PATCH', `/${dId}`, { title: null }, auth);
  record(r.status === 422 && r.json.errors?.title && Flyins.getEvent(dId).title === `Smoke Delanson breakfast ${stamp}`, 'PATCH clearing a required field is invalid, unchanged');
  r = await call('POST', '', { title: `Smoke second event ${stamp}`, date: day(45), airport: 'KSCH', link: 'https://example.org/s' }, auth);
  const sId = r.json?.id;
  r = await call('PATCH', `/${sId}`, { title: `Smoke Delanson breakfast ${stamp}` }, auth);
  record(r.status === 200 && r.json.status === 'duplicate' && r.json.id === dId && Flyins.getEvent(sId).title === `Smoke second event ${stamp}`, 'PATCH onto another event\'s title that day is a duplicate naming it, unchanged');
  r = await call('PATCH', '/999999', { time: '9am' }, auth);
  record(r.status === 404, 'PATCH an unknown id: 404');
  r = await call('GET', '/check?airport=klns', null, auth);
  record(r.status === 200 && r.json.airport === 'KLNS' && r.json.distance_mi === 212 && r.json.limit_mi === limit && r.json.within_limit === (212 <= limit), '/check gives the site\'s distance and the limit in force (KLNS 212 mi)', JSON.stringify(r.json));
  r = await call('GET', `/check?airport=4B1&date=${day(45)}`, null, auth);
  record(r.status === 200 && r.json.duplicate?.exists === true && r.json.duplicate.id === dId, '/check with a date finds what is already there that day');
  r = await call('GET', `/check?airport=4B1&date=${day(46)}`, null, auth);
  record(r.json?.duplicate?.exists === false, '/check: nothing there on another day');
  r = await call('GET', '/check?airport=ZZZZ', null, auth);
  record(r.status === 422 && r.json.error === 'Unknown airport', '/check: an unknown airport is 422 "Unknown airport"');
  r = await call('GET', '/check?airport=KLNS');
  record(r.status === 401, '/check needs a key');
  r = await call('GET', `?airport=4b1&from=${day(44)}&to=${day(46)}`, null, auth);
  record(r.status === 200 && r.json.count >= 1 && r.json.events.every((e) => e.airport === '4B1') && r.json.events.some((e) => e.id === dId), 'GET ?airport= lists only that airport, case-insensitive');
  r = await call('GET', '?airport=XXXX', null, auth);
  record(r.status === 200 && r.json.count === 0, 'GET ?airport= with nothing there: 200, count 0');
  r = await call('POST', '', { title: `Smoke unplaced breakfast ${stamp}`, date: day(47), link: 'https://example.org/u' }, auth);
  const hId = r.json?.id;
  record(r.status === 202, 'an event with no place is held');
  r = await call('PATCH', `/${hId}`, { time: '9am' }, auth);
  record(r.status === 202 && r.json.status === 'held' && Flyins.getEvent(hId).hidden && Flyins.getEvent(hId).all_day === 0, 'PATCH that still cannot place it saves the change and keeps it held');
  r = await call('PATCH', `/${hId}`, { town: 'Duanesburg', state: 'NY' }, auth);
  const placed = Flyins.getEvent(hId);
  record(r.status === 200 && r.json.status === 'updated' && !placed.hidden && placed.hide_reason === null && placed.airport === '4B1' && placed.distance_mi === 20 && r.json.event.hidden === false,
    'PATCH with town and state places a held event (Duanesburg -> 4B1, the field named for the town) and shows it', JSON.stringify(r.json).slice(0, 160));
  const cal2 = await req('/members/flyins');
  record(cal2.text.includes(`Smoke unplaced breakfast ${stamp}`), 'the placed event is on the Fly-outs calendar');
  r = await call('POST', '', { title: `Smoke Lancaster breakfast ${stamp}`, date: day(48), airport: 'KLNS', link: 'https://example.org/l' }, auth);
  record(limit >= 212 ? r.status === 201 : r.status === 422, `KLNS (212 mi) is ${limit >= 212 ? 'added' : 'rejected'} at the ${limit}-mile limit`, `-> ${r.status}`);
  // The limit is a setting: lowered to 200, the same check refuses KLNS, and what is already posted stays.
  const lncId = r.json?.id;
  config.flyins.radiusMiles = 200;
  const [low] = checkList({ format: 'csv', items: [{ line: 1, title: `Smoke Lancaster again ${stamp}`, date: day(49), airport: 'KLNS', link: 'https://example.org/l' }] });
  config.flyins.radiusMiles = limit;
  record(low.status === 'skip' && low.code === 'far' && /212 miles from 4B0, over the 200-mile limit/.test(low.reason), 'with the limit at 200, KLNS is refused, naming the distance and the limit');
  if (lncId) record(Boolean(Flyins.getEvent(lncId)) && !Flyins.getEvent(lncId).hidden, 'events already posted are not re-checked when the limit changes');
  r = await call('DELETE', `/${dId}`, null, otherAuth);
  record(r.status === 403, 'DELETE another key\'s event: still 403');
  run('DELETE FROM api_keys WHERE id = ?', [other.id]);
  page = await req('/members/admin/api-keys');
  const keyId = get('SELECT id FROM api_keys WHERE name = ?', [`Smoke assistant ${stamp}`]).id;
  await req(`/members/admin/api-keys/${keyId}/delete`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(Boolean(ApiKeys.getKey(keyId)), 'a key still in use cannot be deleted');
  await req(`/members/admin/api-keys/${keyId}/revoke`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  r = await call('GET', '', null, auth);
  record(r.status === 401, 'a revoked key stops working at once');
  const added = all('SELECT id FROM flyin_events WHERE api_key_id = ?', [keyId]).map((e) => e.id);
  page = await req('/members/admin/api-keys');
  await req(`/members/admin/api-keys/${keyId}/delete`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(!ApiKeys.getKey(keyId) && added.length > 0 && added.every((id) => Flyins.getEvent(id)), 'a revoked key can be deleted, and the fly-ins it added stay', `${added.length} fly-ins`);
  record(Boolean(get("SELECT 1 AS x FROM audit_log WHERE action = 'api_key.deleted' AND entity_id = ? AND detail = ?", [String(keyId), `Smoke assistant ${stamp}`])), 'and the activity log keeps its name');
  page = await req(`/members/flyins/${added[0]}`);
  record(page.status === 200 && page.text.includes('an API key since deleted'), 'its fly-ins no longer name a key');

  run('DELETE FROM flyin_events WHERE title LIKE ?', [`%${stamp}%`]);
  run('DELETE FROM api_keys WHERE name = ?', [`Smoke assistant ${stamp}`]);
}

console.log('\nEmail to info@ and blocked senders');
if (!config.inbound.webhookSecret || !config.inbound.apiBase.startsWith('http://127.0.0.1')) {
  console.log('  (skipped: run through scripts/container-test.sh, which sets up a stand-in for Resend)');
} else {
  const stamp = Date.now().toString(36);
  const own = config.inbound.addresses[0];
  // A stand-in for Resend's API: GET /emails/receiving/:id answers from this table.
  const mailbox = new Map();
  const stub = http.createServer((rq, rs) => {
    const id = decodeURIComponent(rq.url.split('/').pop());
    const auth = rq.headers.authorization === `Bearer ${config.inbound.apiKey}`;
    const email = rq.url.startsWith('/emails/receiving/') && auth ? mailbox.get(id) : null;
    rs.writeHead(email ? 200 : 404, { 'content-type': 'application/json' });
    rs.end(JSON.stringify(email ?? { message: 'not found' }));
  });
  await new Promise((ok) => stub.listen(Number(new URL(config.inbound.apiBase).port), '127.0.0.1', ok));

  let n = 0;
  const mail = (fromAddr, extra = {}) => {
    const id = `smoke-${stamp}-${(n += 1).toString().padStart(3, '0')}`;
    mailbox.set(id, {
      id,
      from: fromAddr,
      to: [own],
      subject: `Hangar question ${stamp} #${n}`,
      headers: { from: `Pat Sender <${fromAddr}>` },
      text: `Hello, this is test email ${n}.`,
      authentication: { spf: 'pass', dkim: 'pass', dmarc: 'pass' },
      attachments: [],
      ...extra,
    });
    return id;
  };
  const deliver = async (id, { sign = true, secret = config.inbound.webhookSecret, ts } = {}) => {
    const body = JSON.stringify({ type: 'email.received', created_at: new Date().toISOString(), data: { email_id: id } });
    const headers = { 'content-type': 'application/json', ...(sign ? signForTest(body, secret, undefined, ts) : {}) };
    const res = await fetch(`${BASE}/hooks/resend`, { method: 'POST', headers, body });
    return { status: res.status, json: await res.json().catch(() => ({})) };
  };
  const filed = (id) => get('SELECT * FROM contact_messages WHERE provider_id = ?', [id]);

  let id = mail(`pat.${stamp}@example.org`);
  let r = await deliver(id, { sign: false });
  record(r.status === 401 && !filed(id), 'an unsigned webhook is refused', `-> ${r.status}`);
  r = await deliver(id, { secret: `whsec_${crypto.randomBytes(24).toString('base64')}` });
  record(r.status === 401 && !filed(id), 'one signed with the wrong secret is refused', `-> ${r.status}`);
  r = await deliver(id, { ts: Math.floor(Date.now() / 1000) - 600 });
  record(r.status === 401 && !filed(id), 'a replayed one (ten minutes old) is refused', `-> ${r.status}`);

  r = await deliver(id);
  const row = filed(id);
  record(r.status === 200 && r.json.outcome === 'accepted' && row?.source === 'email', 'a signed one is fetched and filed in the contact inbox', `-> ${r.status} ${r.json.outcome}`);
  record(row?.name === 'Pat Sender' && row?.topic === `Email: Hangar question ${stamp} #1` && row?.message.includes('test email 1'), 'with the name from the From header, the subject as topic, and the text');
  r = await deliver(id);
  record(r.json.outcome === 'duplicate' && get('SELECT COUNT(*) AS n FROM contact_messages WHERE provider_id = ?', [id]).n === 1, 'a repeated notice files nothing twice', r.json.outcome);
  record(!get("SELECT id FROM email_outbox WHERE to_addr = ? AND subject LIKE ?", [own, `%${stamp}%`]), 'the notification never goes to the address that receives it (no loop)');

  r = await deliver(mail(`html.${stamp}@example.org`, { text: '', html: '<p>Line one &amp; more</p><script>alert(1)</script><p>Line <b>two</b></p>' }));
  const htmlRow = get('SELECT message FROM contact_messages WHERE email = ?', [`html.${stamp}@example.org`]);
  record(htmlRow && htmlRow.message === 'Line one & more\nLine two', 'an HTML-only email is kept as plain text, scripts and tags gone', JSON.stringify(htmlRow?.message));

  const drops = [
    ['not_ours', mail(`x.${stamp}@example.org`, { to: [`sales@${own.split('@')[1]}`] }), 'mail to an address we do not use'],
    ['automated', mail(`ooo.${stamp}@example.org`, { headers: { from: `ooo.${stamp}@example.org`, 'auto-submitted': 'auto-replied' } }), 'an out-of-office reply'],
    ['automated', mail(`mailer-daemon@example.org`), 'a bounce'],
    ['failed_checks', mail(`forged.${stamp}@example.org`, { authentication: { spf: 'pass', dkim: 'fail', dmarc: 'fail' } }), 'a sender that fails DMARC'],
    ['empty', mail(`blank.${stamp}@example.org`, { text: '   ' }), 'an empty email'],
  ];
  for (const [want, did, label] of drops) {
    r = await deliver(did);
    record(r.status === 200 && r.json.outcome === want && !filed(did), `${label} is dropped (${want})`, r.json.outcome);
  }

  // Keeps sending: blocked automatically on the one past the hourly limit.
  const flood = `flood.${stamp}@spam.example`;
  const outcomes = [];
  for (let i = 0; i <= config.inbound.maxPerHour; i += 1) outcomes.push((await deliver(mail(flood))).json.outcome);
  const auto = get('SELECT * FROM sender_blocklist WHERE pattern = ?', [flood]);
  record(outcomes.slice(0, -1).every((o) => o === 'accepted') && outcomes.at(-1) === 'auto_blocked' && auto?.auto === 1,
    `a stranger sending more than ${config.inbound.maxPerHour} in an hour is blocked automatically`, outcomes.join(','));
  r = await deliver(mail(flood));
  record(r.json.outcome === 'blocked', 'and stays blocked', r.json.outcome);

  // A member is slowed, never blocked.
  const member = Users.findByEmail(EMAIL);
  const memberOut = [];
  for (let i = 0; i <= config.inbound.maxPerHour; i += 1) memberOut.push((await deliver(mail(member.email))).json.outcome);
  record(memberOut.at(-1) === 'slowed' && !get('SELECT id FROM sender_blocklist WHERE pattern = ?', [member.email]),
    'a member who sends too often is held back but not blocked', memberOut.join(','));

  // The website form obeys the same list, and says "sent" either way.
  let page = await req('/contact');
  const before = get('SELECT COUNT(*) AS n FROM contact_messages').n;
  r = await req('/contact', { method: 'POST', body: { _csrf: csrfFrom(page.text), name: 'Flood', email: flood, topic: 'General question', message: 'Trying the website form instead of email.', rendered_at: String(Date.now() - 9000) } });
  record(r.status === 302 && /sent=1/.test(r.res.headers.get('location') ?? '') && get('SELECT COUNT(*) AS n FROM contact_messages').n === before,
    'a blocked sender using the contact form is told it was sent, and nothing is filed', `-> ${r.status}`);

  // The editor's page.
  page = await req('/members/admin/messages');
  record(page.status === 200 && page.text.includes('title="Arrived by email, not through the website form"') && page.text.includes('id="blocked-senders"') && page.text.includes(flood),
    'the inbox marks email, and lists blocked senders');
  record(page.text.includes('Kept sending; blocked automatically') && page.text.includes('Failed sender checks'), 'and says why recent mail was held back');
  const gmail = Number(run(`INSERT INTO contact_messages (name, email, message, created_at) VALUES ('G', ?, 'hi', ?)`, [`g.${stamp}@gmail.com`, new Date().toISOString()]).lastInsertRowid);
  page = await req('/members/admin/messages');
  record(!page.text.includes('Block all @gmail.com') && page.text.includes(`Block all @example.org`), 'there is no button to block all of gmail.com');
  r = await req(`/members/admin/messages/${gmail}/block`, { method: 'POST', body: { _csrf: csrfFrom(page.text), scope: 'domain' } });
  record(r.status === 302 && !get("SELECT id FROM sender_blocklist WHERE pattern = '@gmail.com'"), 'and a forged request for it is refused');

  r = await req(`/members/admin/messages/${row.id}/block`, { method: 'POST', body: { _csrf: csrfFrom(page.text), scope: 'domain' } });
  const domainBlock = get("SELECT * FROM sender_blocklist WHERE pattern = '@example.org'");
  record(r.status === 302 && domainBlock && !domainBlock.auto && get('SELECT archived_at FROM contact_messages WHERE id = ?', [row.id]).archived_at,
    'Block all @domain from a message blocks the domain and clears the message');
  r = await deliver(mail(`someone.else.${stamp}@mail.example.org`));
  record(r.json.outcome === 'blocked', 'a domain block covers its subdomains too', r.json.outcome);

  page = await req('/members/admin/messages');
  r = await req('/members/admin/senders/block', { method: 'POST', body: { _csrf: csrfFrom(page.text), pattern: 'not an address' } });
  record(r.status === 400 && r.text.includes('Enter an email address'), 'a nonsense entry is refused with a reason', `-> ${r.status}`);
  r = await req('/members/admin/senders/block', { method: 'POST', body: { _csrf: csrfFrom(page.text), pattern: `Seo.${stamp}@Spam.Example`, reason: 'SEO spam' } });
  record(r.status === 302 && get('SELECT id FROM sender_blocklist WHERE pattern = ?', [`seo.${stamp}@spam.example`]), 'an editor can block an address by hand (case does not matter)');

  r = await req(`/members/admin/senders/${auto.id}/unblock`, { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
  record(r.status === 302 && !get('SELECT id FROM sender_blocklist WHERE id = ?', [auto.id]), 'Unblock removes an entry');
  r = await deliver(mail(flood));
  record(r.json.outcome === 'accepted', 'and the unblocked sender starts with a clean slate, not straight back on the list', r.json.outcome);
  record(get("SELECT COUNT(*) AS n FROM audit_log WHERE action IN ('sender.blocked', 'sender.blocked.auto', 'sender.unblocked')").n >= 4, 'blocking and unblocking are in the activity log');

  stub.close();
  run('DELETE FROM sender_blocklist');
  run('DELETE FROM inbound_events');
  run("DELETE FROM contact_messages WHERE provider_id LIKE ? OR id = ?", [`smoke-${stamp}-%`, gmail]);
}

console.log('\nHeld hostnames (opening-soon page)');
if (!config.hold.hosts.length) {
  console.log('  (skipped: run through scripts/container-test.sh, which holds a test hostname)');
} else {
  const target = new URL(BASE);
  const asHost = (path, host) => new Promise((resolve, reject) => {
    const r = http.request({ hostname: target.hostname, port: target.port, path: `${target.pathname.replace(/\/$/, '')}${path}`, headers: { host } }, (res) => {
      let body = '';
      res.on('data', (c) => { body += c; });
      res.on('end', () => resolve({ status: res.statusCode, headers: res.headers, body }));
    });
    r.on('error', reject);
    r.end();
  });
  const held = config.hold.hosts[0];
  let r = await asHost('/', held);
  record(r.status === 503 && r.body.includes('Our new website opens on') && r.body.includes('EAA Chapter 1699'), 'a held hostname gets the opening-soon page', `-> ${r.status}`);
  record(r.headers['cache-control'] === 'no-store' && /noindex/.test(r.headers['x-robots-tag'] ?? '') && Number(r.headers['retry-after']) > 0, 'which is not cached, not indexed, and says when to come back');
  r = await asHost('/members/admin/messages', held);
  const r2 = await asHost('/css/site.css', held);
  const r3 = await asHost('/hooks/resend', held);
  record(r.status === 503 && r2.status === 503 && r3.status === 503, 'every path on it is held, members area, files and webhooks included');
  r = await asHost('/healthz', held);
  record(r.status === 200, 'except the health check', `-> ${r.status}`);
  r = await asHost('/', `${held.toUpperCase()}.`);
  record(r.status === 503, 'the hostname matches whatever the case and a trailing dot', `-> ${r.status}`);
  r = await asHost('/', target.host);
  record(r.status === 200 && !r.body.includes('Our new website opens on'), 'the site\'s own address is unaffected', `-> ${r.status}`);
}

console.log('\nCleanup');
{
  // Sections that step the scheduler through 2031 also draft its newsletters.
  run("DELETE FROM newsletters WHERE month_key >= '2031'");
  const { text } = await req('/members/builds');
  const id = text.match(/\/members\/builds\/(\d+)\/edit/)?.[1];
  if (id) {
    const form = await req(`/members/builds/${id}/edit`);
    const gone = await req(`/members/builds/${id}/delete`, { method: 'POST', body: { _csrf: csrfFrom(form.text) } });
    record(gone.status === 302, 'delete the test build', `→ ${gone.status}`);
  } else {
    record(false, 'find the test build to delete');
  }

  const locker = await req('/members/locker?q=Smoke%20Test%20Wrench');
  const toolId = locker.text.match(/href="[^"]*\/members\/locker\/(\d+)"/)?.[1];
  if (toolId) {
    const form = await req(`/members/locker/${toolId}/edit`);
    const gone = await req(`/members/locker/${toolId}/delete`, { method: 'POST', body: { _csrf: csrfFrom(form.text) } });
    record(gone.status === 302, 'delete the test tool', `→ ${gone.status}`);
  } else {
    record(false, 'find the test tool to delete');
  }

  // Fetch twice: the first response still carries the "removed" flash message,
  // which mentions the tool by name and would false-positive this check.
  await req('/members/locker');
  const check = await req('/members/locker');
  record(!check.text.includes('Smoke Test Wrench'), 'no test records left behind');
}

/* ------------------------------------------------------------- logout */
console.log('\nSign out');
{
  const { text } = await req('/members/account');
  const out = await req('/logout', { method: 'POST', body: { _csrf: csrfFrom(text) } });
  record(out.status === 302, 'sign out', `→ ${out.status}`);
  const after = await req('/members');
  record(after.status === 302, 'members area gated again after sign out', `→ ${after.status}`);
}


console.log('\nTest mode');
{
  let login = await req('/login');
  if (!config.testMode) {
    record(!login.text.includes('test-mode/sign-in') && !login.text.includes('test-mode-strip'), 'test mode is off: no sample sign-ins on the login page');
    let r = await req('/test-mode');
    record(r.status === 404, 'and no switch page', `-> ${r.status}`);
    r = await req('/test-mode/sign-in', { method: 'POST', body: { _csrf: csrfFrom(login.text), key: 'admin' } });
    record(r.status === 404, 'and the one-click sign-in does not exist', `-> ${r.status}`);
    const t = Users.findByEmail('test.admin@example.com');
    record(!t || !get('SELECT password_hash FROM users WHERE id = ?', [t.id]).password_hash, 'test accounts have no password while it is off');
  } else {
    record(login.text.includes('test-mode-strip') && login.text.includes('test-mode/sign-in'), 'test mode: the login page lists sample sign-ins');
    for (const [key, check] of [
      ['member', (u) => u.role === 'member' && !u.board_role],
      ['editor', (u) => u.role === 'editor'],
      ['admin', (u) => u.role === 'admin'],
      ['president', (u) => u.board_role === 'president'],
      ['board_member', (u) => u.board_role === 'board_member'],
    ]) {
      login = await req('/login');
      const r = await req('/test-mode/sign-in', { method: 'POST', body: { _csrf: csrfFrom(login.text), key } });
      const page = await req('/members/account');
      const last = get("SELECT user_id FROM audit_log WHERE action = 'auth.login.test_mode' ORDER BY id DESC LIMIT 1");
      const u = last && Users.findById(last.user_id);
      const email = u?.email;
      record(r.status === 302 && page.status === 200 && u && check(u), `one click signs in as the ${key.replace('_', ' ')}`, `-> ${r.status} ${email}`);
      const out = await req('/logout', { method: 'POST', body: { _csrf: csrfFrom(page.text) } });
      void out;
    }
    login = await req('/login');
    const r = await req('/test-mode/sign-in', { method: 'POST', body: { _csrf: csrfFrom(login.text), key: 'someone-else' } });
    record(r.status === 404, 'only the listed people can be signed in as', `-> ${r.status}`);
    const res = await req('/login', { method: 'POST', body: { _csrf: csrfFrom(login.text), email: 'test.member@example.com', password: 'test-mode-hangar-1699' } });
    record(res.status === 302, 'the shown password works on the normal form', `-> ${res.status}`);
    const acct = await req('/members/account');
    await req('/logout', { method: 'POST', body: { _csrf: csrfFrom(acct.text) } });
  }
}

/*
 * Remove the suite's administrator, so it does not sit in the members directory
 * or the admin list looking like a real person. Done last, after sign-out, and
 * directly rather than through the UI: the site deliberately makes deleting a
 * member a considered act, and this is not one. Foreign keys cascade, so
 * anything the run created and missed goes with it.
 */
{
  const me = Users.findByEmail(EMAIL);
  if (me) run('DELETE FROM users WHERE id = ?', [me.id]);
  record(!Users.findByEmail(EMAIL), 'the suite removed its own test account');
}

console.log(`\n${pass} passed, ${fail} failed\n`);
process.exit(fail ? 1 : 0);
