import express from 'express';
import { inboundEnabled, verifySignature, handleReceived } from '../lib/inbound.js';
import config from '../config.js';

/**
 * Webhooks: programs, not people. Mounted in app.js before the body parsers,
 * sessions, the Origin check and CSRF, because a webhook carries none of
 * those; its signature is its credential, and that is checked over the raw
 * bytes before anything is parsed.
 */
const router = express.Router();

router.post(
  '/resend',
  express.raw({ type: '*/*', limit: '64kb' }),
  async (req, res) => {
    // Not set up: answer as if the route did not exist.
    if (!inboundEnabled()) return res.status(404).json({ ok: false });

    const raw = Buffer.isBuffer(req.body) ? req.body : Buffer.alloc(0);
    const headers = {
      'svix-id': req.get('svix-id'),
      'svix-timestamp': req.get('svix-timestamp'),
      'svix-signature': req.get('svix-signature'),
    };
    if (!verifySignature(raw, headers, config.inbound.webhookSecret)) {
      console.warn('[inbound] refused a webhook with a missing or wrong signature');
      return res.status(401).json({ ok: false });
    }

    let event;
    try {
      event = JSON.parse(raw.toString('utf8'));
    } catch {
      return res.status(400).json({ ok: false });
    }
    // Only received mail matters here; acknowledge anything else so it is not retried.
    if (event?.type !== 'email.received') return res.json({ ok: true, ignored: event?.type ?? null });
    const emailId = event?.data?.email_id;
    if (!emailId) return res.status(400).json({ ok: false });

    try {
      const outcome = await handleReceived(emailId);
      return res.json({ ok: true, outcome });
    } catch (err) {
      // Resend retries a failed delivery, so a brief API outage loses nothing.
      console.error('[inbound] could not handle', emailId, err.message);
      return res.status(502).json({ ok: false });
    }
  }
);

export default router;
