import express from 'express';
import * as Users from '../models/users.js';
import * as Newsletter from '../lib/newsletter.js';
import { validate, f, ValidationError } from '../lib/validate.js';
import { isPaused } from '../lib/scheduler.js';
import { asyncRoute } from '../middleware/errors.js';
import { absoluteUrl } from '../middleware/base-path.js';
import { audit } from '../lib/audit.js';

/**
 * The newsletter part of the JSON API, so the President can work from their own
 * AI assistant. Mounted by routes/api.js, which has already checked the key and
 * that its purpose is the newsletter. Documented in docs/api.md.
 *
 *   GET  /api/newsletter           read the month's current one
 *   PUT  /api/newsletter/message   write the message, making the draft if needed
 *   POST /api/newsletter/sample    a sample to the key's owner
 *   POST /api/newsletter/approve   approve and send; the President's own key only
 *
 * A key can do what its owner can do right now. The owner is looked up on every
 * request, so a change of President, or a suspension, takes effect at once.
 */
const router = express.Router();
const json = (res, status, body) => res.status(status).json(body);

router.use((req, res, next) => {
  const owner = req.apiKey.ownerId ? Users.findById(req.apiKey.ownerId) : null;
  if (owner?.status !== 'active' || !Users.canEditNewsletter(owner)) {
    return json(res, 403, { error: "This key's owner may not work on the newsletter. It takes a key made by the President or an administrator." });
  }
  req.keyOwner = owner;
  req.via = `Through the API, with the key "${req.apiKey.name}".`;
  return next();
});

function present(n, owner) {
  const needsMessage = Newsletter.hasPlaceholder(n.message);
  return {
    status: n.status,
    month: n.month_key,
    title: `${n.monthLabel} newsletter`,
    subject: n.subject,
    revision: n.revision,
    message: needsMessage ? null : n.message,
    needs_message: needsMessage,
    sections: Newsletter.sectionsOf(n).map((s) => ({ heading: s.heading, markdown: s.md })),
    recipients: n.recipients ?? Newsletter.audience().length,
    sent_at: n.sent_at,
    can_approve: n.status === 'draft' && !needsMessage && Users.canApproveNewsletter(owner),
    page_url: absoluteUrl(`/members/newsletters/${n.id}`),
  };
}

/** Why a newsletter that is past changing is, for a 409. */
const closed = (n) =>
  n.status === 'cancelled'
    ? `The ${n.monthLabel} newsletter was skipped. An administrator can delete it on the Automation page so it can be started again.`
    : `The ${n.monthLabel} newsletter has already been sent.`;
const isOpen = (n) => ['draft', 'approved'].includes(n.status);

/** JSON bodies only, as in the rest of the API. */
function needJson(req, res, next) {
  if (!req.is('application/json')) return json(res, 415, { error: 'Send JSON, with Content-Type: application/json.' });
  if (!req.body || typeof req.body !== 'object' || Array.isArray(req.body)) return json(res, 400, { error: 'Send a JSON object.' });
  return next();
}

/** The open newsletter for the calls that need one. */
function needDraft(req, res, next) {
  const { label, existing } = Newsletter.runnable();
  if (!existing) return json(res, 404, { error: `There is no ${label} newsletter yet. Saving a message (PUT /api/newsletter/message) makes it.` });
  if (!isOpen(existing)) return json(res, 409, { error: closed(existing) });
  req.newsletter = existing;
  return next();
}

router.get('/', (req, res) => {
  const { key, label, existing } = Newsletter.runnable();
  if (existing) return json(res, 200, present(existing, req.keyOwner));
  return json(res, 200, { status: 'none', month: key, title: `${label} newsletter`, note: 'No draft yet. Saving a message makes it.' });
});

router.put(
  '/message',
  needJson,
  asyncRoute(async (req, res) => {
    let data;
    try {
      if (typeof req.body.message !== 'string') throw new ValidationError({ message: 'message is needed, as text.' });
      data = validate(req.body, { message: f.string({ min: 1, max: 10_000, label: 'message' }) });
    } catch (err) {
      if (err instanceof ValidationError) return json(res, 422, { error: Object.values(err.errors).join(' ') });
      throw err;
    }
    if (Newsletter.hasPlaceholder(data.message)) return json(res, 422, { error: 'That is the placeholder, not a message.' });

    const { key, existing } = Newsletter.runnable();
    let n = existing;
    if (n && !isOpen(n)) return json(res, 409, { error: closed(n) });
    // Somebody's own words are not overwritten by accident.
    if (n?.message?.trim() && !Newsletter.hasPlaceholder(n.message) && n.message !== data.message && req.body.replace !== true) {
      return json(res, 409, { error: 'A message is already written. To overwrite it, send "replace": true as well.', message: n.message, revision: n.revision });
    }
    if (!n) {
      n = await Newsletter.createDraft(key, { user: req.keyOwner });
      if (!n) return json(res, 409, { error: 'The draft was being made at the same moment. Try again.' });
      audit(req, 'api.newsletter.drafted', { userId: req.keyOwner.id, entity: 'newsletter', entityId: n.id, detail: req.apiKey.name });
    }
    const saved = Newsletter.edit(n.id, { ...n, message: data.message }, n.revision, req.keyOwner, { via: req.via });
    if (!saved.ok) return json(res, 409, { error: saved.stale ? 'The newsletter changed at the same moment. Read it and try again.' : saved.reason });
    audit(req, 'api.newsletter.message', { userId: req.keyOwner.id, entity: 'newsletter', entityId: n.id, detail: req.apiKey.name });
    return json(res, existing ? 200 : 201, present(saved.newsletter, req.keyOwner));
  })
);

router.post(
  '/sample',
  needDraft,
  asyncRoute(async (req, res) => {
    const n = req.newsletter;
    await Newsletter.sendSample(n, req.keyOwner);
    audit(req, 'api.newsletter.sample', { userId: req.keyOwner.id, entity: 'newsletter', entityId: n.id, detail: req.apiKey.name });
    return json(res, 202, { status: 'sample_sent', sent_to: req.keyOwner.email, revision: n.revision, needs_message: Newsletter.hasPlaceholder(n.message) });
  })
);

/** Before anything else about the newsletter is given away: is this the President's own key? */
function needPresident(req, res, next) {
  if (Users.canApproveNewsletter(req.keyOwner)) return next();
  audit(req, 'api.newsletter.approve_refused', { userId: req.keyOwner.id, detail: req.apiKey.name });
  return json(res, 403, { error: 'Only a key made by the President can approve and send the newsletter.' });
}

router.post(
  '/approve',
  needPresident,
  needJson,
  needDraft,
  asyncRoute(async (req, res) => {
    const n = req.newsletter;
    if (!Number.isInteger(req.body.revision)) {
      return json(res, 422, { error: 'Send the revision you are approving, as a number: read the newsletter first (GET /api/newsletter).' });
    }
    const result = Newsletter.approve(n.id, req.body.revision, req.keyOwner, { via: req.via });
    if (!result.ok) {
      const error = result.stale ? `It has changed since revision ${req.body.revision}. Read it again before approving. Nothing was sent.` : result.reason;
      return json(res, result.field ? 422 : 409, { error, revision: n.revision });
    }
    audit(req, 'api.newsletter.approved', { userId: req.keyOwner.id, entity: 'newsletter', entityId: n.id, detail: req.apiKey.name });
    if (isPaused()) {
      return json(res, 202, { ...present(Newsletter.getNewsletter(n.id), req.keyOwner), note: 'Approved. All sending is paused on the site; it goes out when an administrator resumes it.' });
    }
    await Newsletter.sendApproved();
    return json(res, 200, present(Newsletter.getNewsletter(n.id), req.keyOwner));
  })
);

export default router;
