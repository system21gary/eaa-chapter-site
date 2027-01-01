import express from 'express';
import * as Users from '../models/users.js';
import { requireAuth } from '../middleware/auth.js';
import { writeLimiter } from '../middleware/rate-limit.js';
import { asyncRoute } from '../middleware/errors.js';
import { validate, f, ValidationError } from '../lib/validate.js';
import { normaliseRichField } from '../lib/richtext.js';
import { audit } from '../lib/audit.js';
import * as Newsletter from '../lib/newsletter.js';
import { isPaused } from '../lib/scheduler.js';
import { PRESIDENT_SIGNATURE } from '../lib/mailer.js';

/**
 * The monthly newsletter: the President reads, edits and approves it; an
 * administrator can help with the wording. See lib/newsletter.js for when it is
 * drafted and how it is sent. Listed on the Automation page.
 */
const router = express.Router();
router.use(requireAuth);

const forbid = (message) => Object.assign(new Error(message), { status: 403 });
router.use((req, res, next) =>
  next(Users.canEditNewsletter(req.user) ? undefined : forbid('The newsletter is prepared by the President and the administrators.'))
);

const RICH = ['message', ...Newsletter.SECTIONS.map((s) => s.column)];
const schema = {
  subject: f.string({ min: 3, max: 140, label: 'Subject' }),
  message: f.optionalString({ max: 10_000, label: 'Your message' }),
  ...Object.fromEntries(Newsletter.SECTIONS.map((s) => [s.column, f.optionalString({ max: 20_000, label: s.heading })])),
};

function show(req, res, n, { errors = {}, form = null, problem = null, status = 200 } = {}) {
  const open = ['draft', 'approved'].includes(n.status);
  return res.status(status).render('members/newsletter.njk', {
    title: `Newsletter: ${n.monthLabel}`,
    robots: 'noindex',
    editorAssets: open,
    newsletter: n,
    form: form ?? n,
    errors,
    problem,
    sections: Newsletter.sectionsOf(n),
    fields: Newsletter.fieldsOf(n),
    signature: PRESIDENT_SIGNATURE,
    placeholder: Newsletter.hasPlaceholder(n.message),
    log: Newsletter.listLog(n.id),
    statusLabels: Newsletter.STATUS_LABELS,
    audience: Newsletter.audience().length,
    paused: isPaused(),
    can: { edit: open, remove: req.user.role === 'admin' && Newsletter.canDelete(n), approve: Users.canApproveNewsletter(req.user) && n.status === 'draft' },
  });
}

const back = (req, res, path, type, message) => {
  req.flash(type, message);
  return req.session.save(() => res.redirect(path));
};
const pageOf = (n) => `/members/newsletters/${n.id}`;

/** Run by hand from the Automation page, for when the schedule did not make it. */
router.post(
  '/',
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    if (req.user.role !== 'admin') return next(forbid('Only an administrator can start a newsletter by hand.'));
    const month = Newsletter.runnable();
    const n = !month.existing && (await Newsletter.createDraft(month.key, { user: req.user }));
    if (!n) return back(req, res, '/members/admin/schedule', 'error', `There is already a ${month.label} newsletter.`);
    audit(req, 'newsletter.drafted', { entity: 'newsletter', entityId: n.id });
    return back(req, res, pageOf(n), 'success', `The ${n.monthLabel} newsletter is drafted.${Users.listBoard().some(Users.canApproveNewsletter) ? ' The President has been emailed.' : ' Nobody holds the President\'s seat, so nobody was told.'}`);
  })
);

router.param('id', (req, res, next, id) => {
  req.newsletter = Newsletter.getNewsletter(id);
  next(req.newsletter ? undefined : 'route');
});

router.get('/:id', (req, res) => show(req, res, req.newsletter));

/**
 * One form, three buttons: save; save and email me a sample; save and approve.
 * All of them save first, so what is sampled or sent is what was on the screen.
 */
router.post(
  '/:id',
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const n = req.newsletter;
    const then = String(req.body.then ?? 'save');
    if (then === 'approve' && !Users.canApproveNewsletter(req.user)) return next(forbid('Only the President can approve the newsletter.'));

    const body = RICH.reduce((acc, field) => normaliseRichField(acc, field), req.body);
    let data;
    try {
      data = validate(body, schema);
    } catch (err) {
      if (err instanceof ValidationError) return show(req, res, n, { errors: err.errors, form: body, status: 400 });
      throw err;
    }
    const saved = Newsletter.edit(n.id, data, req.body.revision, req.user);
    if (!saved.ok) {
      if (saved.stale) return show(req, res, n, { form: body, problem: saved.reason, status: 409 });
      return back(req, res, pageOf(n), 'error', saved.reason);
    }
    audit(req, 'newsletter.edited', { entity: 'newsletter', entityId: n.id });

    if (then === 'sample') {
      await Newsletter.sendSample(saved.newsletter, req.user);
      audit(req, 'newsletter.sample', { entity: 'newsletter', entityId: n.id });
      return back(req, res, pageOf(n), 'success', `Saved. A sample is on its way to ${req.user.email}.`);
    }
    if (then === 'approve') {
      const result = Newsletter.approve(n.id, saved.newsletter.revision, req.user);
      if (!result.ok) return back(req, res, pageOf(n), 'error', result.reason);
      audit(req, 'newsletter.approved', { entity: 'newsletter', entityId: n.id });
      if (isPaused()) return back(req, res, pageOf(n), 'success', 'Approved. All sending is paused at the moment, so it will go out when an administrator resumes it.');
      const sent = (await Newsletter.sendApproved()).find((s) => s.id === n.id);
      const count = sent?.recipients ?? 0;
      return back(req, res, pageOf(n), 'success', `Approved and on its way to ${count} member${count === 1 ? '' : 's'}.`);
    }
    return back(req, res, pageOf(n), 'success', saved.withdrew ? 'Saved. It had been approved, so it needs approving again.' : 'Saved.');
  })
);

router.post('/:id/refresh', writeLimiter, (req, res) => {
  const result = Newsletter.refresh(req.newsletter.id, req.body.revision, req.user);
  if (!result.ok) return back(req, res, pageOf(req.newsletter), 'error', result.stale ? 'Somebody else changed this newsletter meanwhile. Here is their version; press it again if you still want to.' : result.reason);
  audit(req, 'newsletter.refreshed', { entity: 'newsletter', entityId: req.newsletter.id });
  return back(req, res, pageOf(req.newsletter), 'success', 'The automatic sections are up to date. Your message was not touched.');
});

router.post('/:id/cancel', writeLimiter, (req, res) => {
  if (!Newsletter.cancel(req.newsletter.id, req.user)) return back(req, res, pageOf(req.newsletter), 'error', 'This newsletter can no longer be changed.');
  audit(req, 'newsletter.cancelled', { entity: 'newsletter', entityId: req.newsletter.id });
  return back(req, res, pageOf(req.newsletter), 'success', `There will be no ${req.newsletter.monthLabel} newsletter. Its news carries over to the next one.`);
});

router.post('/:id/delete', writeLimiter, (req, res, next) => {
  if (req.user.role !== 'admin') return next(forbid('Only an administrator can delete a newsletter.'));
  const n = req.newsletter;
  if (!Newsletter.remove(n.id)) return back(req, res, pageOf(n), 'error', 'A newsletter that has been sent cannot be deleted.');
  audit(req, 'newsletter.deleted', { entity: 'newsletter', entityId: n.id, detail: n.month_key });
  return back(req, res, '/members/admin/schedule', 'success', `The ${n.monthLabel} newsletter is deleted. The site will not draft it again unless you run it.`);
});

export default router;
