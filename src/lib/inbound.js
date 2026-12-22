import crypto from 'node:crypto';
import sanitizeHtml from 'sanitize-html';
import config from '../config.js';
import { get, run, nowIso } from '../db/index.js';
import * as Senders from '../models/senders.js';
import * as Users from '../models/users.js';
import { sendMail, contactNotificationEmail } from './mailer.js';
import { audit } from './audit.js';

/**
 * Email to the chapter's address (info@), received by Resend and posted here.
 *
 * The flow, kept deliberately narrow:
 *
 *   1. Resend receives the mail (the domain's MX points at it) and POSTs a
 *      small `email.received` notice to /hooks/resend. The notice carries no
 *      text, only an id, so a forged one could at most make us look up an id.
 *   2. The notice is signed (Svix scheme). Anything unsigned, wrongly signed
 *      or older than five minutes is refused before it is even parsed.
 *   3. We fetch the email itself from Resend's API with our own key, over
 *      HTTPS, so its content comes from Resend and not from whoever called us.
 *   4. It is screened: an address we answer for? automatic mail (bounce,
 *      auto-reply, list)? failed sender checks? blocked or too frequent
 *      sender (src/models/senders.js)?
 *   5. What survives is filed in the contact inbox as plain text, exactly
 *      like a form message, and the usual notification goes out. Replies are
 *      sent from the site; nobody needs a mailbox.
 *
 * Attachments and HTML are never stored or shown: the text is all we keep.
 */

const TOLERANCE_SECONDS = 5 * 60;

export function inboundEnabled() {
  const c = config.inbound;
  return Boolean(c.addresses.length && c.webhookSecret && c.apiKey);
}

/**
 * Verifies a Svix-signed webhook (the scheme Resend uses): HMAC-SHA256 over
 * "<id>.<timestamp>.<raw body>" with the base64 key after "whsec_", sent as
 * one or more space-separated "v1,<base64>" values.
 */
export function verifySignature(rawBody, headers, secret, nowSeconds = Math.floor(Date.now() / 1000)) {
  const id = headers['svix-id'];
  const timestamp = headers['svix-timestamp'];
  const signatures = headers['svix-signature'];
  if (!id || !timestamp || !signatures || !secret) return false;
  const ts = Number(timestamp);
  if (!Number.isInteger(ts) || Math.abs(nowSeconds - ts) > TOLERANCE_SECONDS) return false;

  let key;
  try {
    key = Buffer.from(String(secret).replace(/^whsec_/, ''), 'base64');
  } catch {
    return false;
  }
  if (!key.length) return false;
  const expected = crypto.createHmac('sha256', key).update(`${id}.${timestamp}.`).update(rawBody).digest();

  for (const part of String(signatures).split(' ')) {
    const [version, value] = part.split(',');
    if (version !== 'v1' || !value) continue;
    let given;
    try {
      given = Buffer.from(value, 'base64');
    } catch {
      continue;
    }
    if (given.length === expected.length && crypto.timingSafeEqual(given, expected)) return true;
  }
  return false;
}

/** Signs a body the way Svix does. For the test suite and the local simulator only. */
export function signForTest(rawBody, secret, id = `msg_${crypto.randomBytes(8).toString('hex')}`, timestamp = Math.floor(Date.now() / 1000)) {
  const key = Buffer.from(String(secret).replace(/^whsec_/, ''), 'base64');
  const sig = crypto.createHmac('sha256', key).update(`${id}.${timestamp}.${rawBody}`).digest('base64');
  return { 'svix-id': id, 'svix-timestamp': String(timestamp), 'svix-signature': `v1,${sig}` };
}

/** The full email from Resend's API. Throws on anything but a clean 200. */
export async function fetchReceived(emailId) {
  if (!/^[A-Za-z0-9-]{8,100}$/.test(String(emailId))) throw new Error('Unexpected email id.');
  const res = await fetch(`${config.inbound.apiBase}/emails/receiving/${encodeURIComponent(emailId)}`, {
    headers: { Authorization: `Bearer ${config.inbound.apiKey}`, Accept: 'application/json' },
    signal: AbortSignal.timeout(10_000),
  });
  if (!res.ok) throw new Error(`Resend answered ${res.status} for the received email.`);
  return res.json();
}

/** "Jane Doe <jane@example.com>" -> { name, address }. */
export function parseFrom(headerValue, fallbackAddress) {
  const raw = String(headerValue ?? '').trim();
  const m = raw.match(/^\s*"?([^"<]*?)"?\s*<([^>]+)>\s*$/);
  const address = Senders.normalize(m ? m[2] : fallbackAddress || raw);
  const name = (m ? m[1] : '').replace(/\s+/g, ' ').trim();
  return { address, name: name || address.split('@')[0] || 'Unknown sender' };
}

function headerOf(email, name) {
  const h = email?.headers || {};
  const key = Object.keys(h).find((k) => k.toLowerCase() === name);
  const v = key ? h[key] : '';
  return Array.isArray(v) ? v.join(', ') : String(v ?? '');
}

/** Bounces, out-of-office replies and list mail: never a person writing to the chapter. */
export function isAutomated(email, address) {
  const auto = headerOf(email, 'auto-submitted').toLowerCase();
  if (auto && auto !== 'no') return true;
  if (/^(bulk|junk|list|auto_reply)$/i.test(headerOf(email, 'precedence').trim())) return true;
  if (headerOf(email, 'list-id') || headerOf(email, 'list-unsubscribe')) return true;
  if (headerOf(email, 'x-autoreply') || headerOf(email, 'x-autorespond')) return true;
  if (/^(mailer-daemon|postmaster|no-?reply|do-?not-?reply|bounces?)([+@]|$)/i.test(address)) return true;
  // Our own mail coming back round (a notification sent to an address we receive for).
  const ownFrom = Senders.normalize(String(config.mail.from).match(/<([^>]+)>/)?.[1] ?? config.mail.from);
  return address === ownFrom;
}

/** SPF/DKIM/DMARC as judged by Resend's receiving server. A DMARC fail is a forged sender. */
export function failsChecks(email) {
  const a = email?.authentication;
  if (!a) return false;
  if (a.dmarc === 'fail') return true;
  return a.spf === 'fail' && a.dkim === 'fail';
}

/** Plain text of the message: the text part, or the HTML stripped to text. */
export function bodyText(email) {
  let text = typeof email?.text === 'string' && email.text.trim() ? email.text : '';
  if (!text && typeof email?.html === 'string') {
    const withBreaks = email.html
      .replace(/<(br|\/p|\/div|\/li|\/h[1-6]|\/tr)\b[^>]*>/gi, '$&\n')
      .replace(/<li\b[^>]*>/gi, '• ');
    text = sanitizeHtml(withBreaks, { allowedTags: [], allowedAttributes: {}, nonTextTags: ['style', 'script', 'head', 'title'] })
      .replace(/&nbsp;/g, ' ')
      .replace(/&lt;/g, '<')
      .replace(/&gt;/g, '>')
      .replace(/&quot;/g, '"')
      .replace(/&#39;/g, "'")
      .replace(/&amp;/g, '&');
  }
  text = text.replace(/\r\n?/g, '\n').replace(/[ \t]+\n/g, '\n').replace(/\n{3,}/g, '\n\n').trim();
  const max = config.inbound.maxChars;
  if (text.length > max) text = `${text.slice(0, max)}\n\n[… message shortened: it was ${text.length.toLocaleString('en-US')} characters]`;
  return text;
}

function addressedToUs(email) {
  const ours = new Set(config.inbound.addresses);
  const all = [email?.to, email?.cc, email?.received_for]
    .flat()
    .filter(Boolean)
    .map((a) => parseFrom(a, a).address);
  return all.some((a) => ours.has(a));
}

/** Where notifications go: the contact address unless that is one we receive (a loop), plus anyone Copied on. */
export function notificationRecipients(kind = 'contact') {
  const own = new Set(config.inbound.addresses);
  const primary = own.has(Senders.normalize(config.site.contactEmail)) ? null : config.site.contactEmail;
  const cc = Users.ccRecipients(kind).filter((a) => !own.has(Senders.normalize(a)));
  if (primary) return { to: primary, cc };
  if (cc.length) return { to: cc[0], cc: cc.slice(1) };
  return null;
}

/**
 * Handles one `email.received` notice. Returns the outcome, for the log and
 * the tests: 'accepted', 'duplicate', or a drop reason from Senders.OUTCOMES.
 */
export async function handleReceived(emailId) {
  if (get('SELECT id FROM contact_messages WHERE provider_id = ?', [String(emailId)])) return 'duplicate';

  const email = await fetchReceived(emailId);
  const { address, name } = parseFrom(headerOf(email, 'from'), email.from);
  const subject = String(email.subject ?? '').replace(/\s+/g, ' ').trim().slice(0, 150);
  const dropAs = (outcome) => {
    Senders.recordEvent({ channel: 'email', sender: address, subject, outcome });
    return outcome;
  };

  if (!/^[^@\s]+@[^@\s]+$/.test(address)) return dropAs('automated'); // no usable sender: nobody to answer
  if (!addressedToUs(email)) return dropAs('not_ours');
  if (isAutomated(email, address)) return dropAs('automated');
  if (failsChecks(email)) return dropAs('failed_checks');

  const screened = Senders.screen({ channel: 'email', sender: address, subject });
  if (!screened.ok) return screened.outcome;

  let message = bodyText(email);
  if (!message) return dropAs('empty');
  const attachments = Array.isArray(email.attachments) ? email.attachments.length : 0;
  if (attachments) {
    message += `\n\n[${attachments} attachment${attachments === 1 ? '' : 's'} not kept. Ask them to send it another way if you need it.]`;
  }

  const topic = subject ? `Email: ${subject}` : 'Email';
  try {
    run(
      `INSERT INTO contact_messages (name, email, topic, message, source, provider_id, created_at)
       VALUES (?, ?, ?, ?, 'email', ?, ?)`,
      [name.slice(0, 100), address, topic.slice(0, 160), message, String(emailId), nowIso()]
    );
  } catch (err) {
    // Two deliveries of the same notice racing each other: the unique index wins.
    if (/UNIQUE/i.test(err.message)) return 'duplicate';
    throw err;
  }
  Senders.recordEvent({ channel: 'email', sender: address, subject, outcome: 'accepted' });
  audit(null, 'contact.received.email', { entity: 'contact_message', detail: address });

  const to = notificationRecipients('contact');
  if (to) {
    await sendMail({
      ...to,
      replyTo: null, // answer from the site, so the reply goes out from the chapter
      ...contactNotificationEmail({ name, email: address, topic, message }),
    });
  }
  return 'accepted';
}
