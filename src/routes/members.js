import express from 'express';
import multer from 'multer';
import config from '../config.js';
import { absoluteUrl } from '../middleware/base-path.js';
import * as Users from '../models/users.js';
import * as Posts from '../models/posts.js';
import * as Tools from '../models/tools.js';
import * as Events from '../models/events.js';
import * as Messages from '../models/messages.js';
import { requireAuth } from '../middleware/auth.js';
import { suggestLocals } from '../lib/suggestions.js';
import { greetingFor } from '../lib/localtime.js';
import { writeLimiter, uploadLimiter } from '../middleware/rate-limit.js';
import { asyncRoute } from '../middleware/errors.js';
import { verifyMultipartCsrf } from '../lib/csrf.js';
import { validate, f, ValidationError } from '../lib/validate.js';
import { processImage, deleteImage } from '../lib/images.js';
import { listUserSessions } from '../lib/session-store.js';
import { audit } from '../lib/audit.js';
import { todosFor, hasDuties } from '../lib/todos.js';
import * as Flyins from '../models/flyins.js';

const router = express.Router();

// Files are buffered in memory and re-encoded; nothing client-supplied ever
// reaches the filesystem.
const upload = multer({
  storage: multer.memoryStorage(),
  limits: { fileSize: config.uploads.maxBytes, files: 1, fields: 20 },
});

router.use(requireAuth);
router.use(suggestLocals({ homeBaseOptions: ['users', 'home_base'] }));

/* -------------------------------------------------------------- dashboard */

/**
 * "Coming up": the next chapter events and the next fly-outs (Fly-outs
 * calendar), in date order. Up to three of each, so neither crowds out the other.
 */
function comingUp(user) {
  const chapter = Events.upcomingEvents({ limit: 3 }).map((e) => ({ ...e, type: 'chapter' }));
  const flyouts = Flyins.upcoming({ viewerId: user.id }).slice(0, 3).map((e) => ({ ...e, type: 'flyout' }));
  return [...chapter, ...flyouts].sort((a, b) => String(a.starts_at).localeCompare(String(b.starts_at)));
}

router.get('/', (req, res) => {
  res.render('members/dashboard.njk', {
    title: 'Members Corner',
    robots: 'noindex',
    posts: Posts.listPosts({ viewer: req.user, limit: 4 }),
    myTools: Tools.listTools({ ownerId: req.user.id, limit: 6 }),
    todos: todosFor(req.user),
    showTodos: hasDuties(req.user),
    myRequests: Tools.requestsByRequester(req.user.id).slice(0, 5),
    upcoming: comingUp(req.user),
    stats: Tools.lockerStats(),
    greeting: greetingFor(),
  });
});

/* ------------------------------------------------------------- directory */

router.get('/directory', (req, res) => {
  res.render('members/directory.njk', {
    title: 'Member directory',
    robots: 'noindex',
    // Built field by field, and email/phone dropped here rather than hidden in
    // the template: a member who opted out must not have those values in the
    // response at all.
    members: Users.listMembers({ status: 'active' }).map((m) => ({
      id: m.id,
      first_name: m.first_name,
      last_name: m.last_name,
      display_name: m.display_name,
      avatar_path: m.avatar_path,
      role: m.role,
      board_role: m.board_role,
      aircraft: m.aircraft,
      home_base: m.home_base,
      eaa_number: m.eaa_number,
      bio: m.bio,
      email: m.share_email ? m.email : null,
      phone: m.share_phone ? m.phone : null,
      can_message: Messages.canMessage(req.user, m),
    })),
  });
});

/*
 * Writing to a member who hides their email. The site sends the message from
 * the chapter's address with Reply-To set to the sender, so the sender's
 * address is shared with the one person they wrote to, and the recipient's
 * stays private unless they reply. Anyone who cannot be messaged this way
 * (shares their email, switched messages off, not active, or is you) gets a
 * 404, the same as a member who does not exist.
 */
function messageTarget(req) {
  const recipient = Users.findById(req.params.id);
  return Messages.canMessage(req.user, recipient) ? recipient : null;
}

function renderMessageForm(res, recipient, { form = {}, errors = {}, status = 200 } = {}) {
  return res.status(status).render('members/message.njk', {
    title: `Message ${Users.displayName(recipient)}`,
    robots: 'noindex',
    recipient: {
      id: recipient.id,
      first_name: recipient.first_name,
      last_name: recipient.last_name,
      display_name: recipient.display_name,
      avatar_path: recipient.avatar_path,
    },
    form,
    errors,
  });
}

router.get('/directory/:id/message', (req, res, next) => {
  const recipient = messageTarget(req);
  if (!recipient) return next();
  return renderMessageForm(res, recipient, { form: { send_copy: 1 } });
});

router.post(
  '/directory/:id/message',
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const recipient = messageTarget(req);
    if (!recipient) return next();

    let data;
    try {
      data = validate(req.body, {
        subject: f.string({ min: 3, max: 120, label: 'Subject' }),
        message: f.string({ min: 10, max: 3000, label: 'Message' }),
        send_copy: f.bool(),
      });
    } catch (err) {
      if (err instanceof ValidationError) {
        return renderMessageForm(res, recipient, {
          form: { ...req.body, send_copy: req.body.send_copy ? 1 : 0 },
          errors: err.errors,
          status: 400,
        });
      }
      throw err;
    }

    const limited = Messages.limitReason(req.user.id, recipient.id);
    if (limited) {
      return renderMessageForm(res, recipient, { form: data, errors: { form: limited }, status: 429 });
    }

    const { sendMail, memberMessageEmail, memberMessageCopyEmail } = await import('../lib/mailer.js');
    const senderName = Users.displayName(req.user);
    const recipientName = Users.displayName(recipient);
    await sendMail({
      to: recipient.email,
      replyTo: req.user.email,
      ...memberMessageEmail({
        recipientName: recipient.first_name,
        senderName,
        senderEmail: req.user.email,
        subject: data.subject,
        message: data.message,
        link: absoluteUrl('/members/account'),
      }),
    });
    if (data.send_copy) {
      await sendMail({
        to: req.user.email,
        ...memberMessageCopyEmail({
          senderName: req.user.first_name,
          recipientName,
          subject: data.subject,
          message: data.message,
        }),
      });
    }
    Messages.recordMessage(req.user.id, recipient.id);

    // Who wrote to whom, never what they said.
    audit(req, 'member.message.sent', { entity: 'user', entityId: recipient.id });
    req.flash('success', `Your message is on its way to ${recipientName}. If they reply, it will come straight to your email.`);
    return req.session.save(() => res.redirect('/members/directory'));
  })
);

/* ---------------------------------------------------------------- account */

router.get('/account', (req, res) => {
  res.render('members/account.njk', {
    title: 'Your account',
    robots: 'noindex',
    form: req.user,
    errors: {},
    sessions: listUserSessions(req.user.id),
    currentSid: req.sessionID,
  });
});

router.post(
  '/account',
  writeLimiter,
  asyncRoute(async (req, res) => {
    let data;
    try {
      data = validate(req.body, {
        display_name: f.optionalString({ max: 80, label: 'Display name' }),
        phone: f.phone(),
        eaa_number: f.optionalString({ max: 20, label: 'EAA number' }),
        aircraft: f.optionalString({ max: 120, label: 'Aircraft' }),
        home_base: f.optionalString({ max: 80, label: 'Home base' }),
        bio: f.optionalString({ max: 1500, label: 'About you' }),
        share_email: f.bool(),
        share_phone: f.bool(),
        accept_messages: f.bool(),
      });
    } catch (err) {
      if (err instanceof ValidationError) {
        return res.status(400).render('members/account.njk', {
          title: 'Your account',
          robots: 'noindex',
          form: {
            ...req.user,
            ...req.body,
            share_email: req.body.share_email ? 1 : 0,
            share_phone: req.body.share_phone ? 1 : 0,
            accept_messages: req.body.accept_messages ? 1 : 0,
          },
          errors: err.errors,
          sessions: listUserSessions(req.user.id),
          currentSid: req.sessionID,
        });
      }
      throw err;
    }

    Users.updateProfile(req.user.id, data);
    audit(req, 'member.profile.updated', { userId: req.user.id });
    req.flash('success', 'Profile saved.');
    return req.session.save(() => res.redirect('/members/account'));
  })
);

/** Optional mail a member can switch off. Account and board mail is never optional. */
router.post('/account/mail', writeLimiter, (req, res) => {
  const prefs = {};
  for (const key of Object.keys(Users.MAIL_PREFS)) prefs[key] = req.body[key] === '1';
  Users.setMailPrefs(req.user.id, prefs);
  audit(req, 'member.mailprefs.updated', {
    userId: req.user.id,
    detail: Object.keys(prefs).map((k) => `${k.replace('mail_', '')}:${prefs[k] ? 'on' : 'off'}`).join(' '),
  });
  req.flash('success', 'Email preferences saved.');
  return req.session.save(() => res.redirect('/members/account'));
});

router.post(
  '/account/avatar',
  uploadLimiter,
  upload.single('avatar'),
  verifyMultipartCsrf,
  asyncRoute(async (req, res) => {
    if (!req.file) {
      req.flash('error', 'Choose an image first.');
      return req.session.save(() => res.redirect('/members/account'));
    }
    const processed = await processImage(req.file.buffer, { folder: 'avatars' });
    if (req.user.avatar_path) await deleteImage(req.user.avatar_path);
    Users.setAvatar(req.user.id, processed.thumbPath);
    audit(req, 'member.avatar.updated', { userId: req.user.id });
    req.flash('success', 'Photo updated.');
    return req.session.save(() => res.redirect('/members/account'));
  })
);

/**
 * A signed-in member changing their own password still goes through the reset
 * email. There is no form anywhere that accepts an old password and a new one,
 * which means a hijacked session alone cannot silently take over the account.
 */
router.post(
  '/account/password',
  writeLimiter,
  asyncRoute(async (req, res) => {
    const { sendMail, passwordResetEmail } = await import('../lib/mailer.js');
    const raw = Users.createPasswordResetToken(req.user.id);
    await sendMail({
      to: req.user.email,
      ...passwordResetEmail({
        name: req.user.first_name,
        link: absoluteUrl(`/reset/${raw}`),
        ttlMinutes: config.auth.resetTokenTtlMinutes,
      }),
    });
    audit(req, 'member.password.resetRequested', { userId: req.user.id });
    req.flash('success', 'Check your email for a link to set a new password.');
    return req.session.save(() => res.redirect('/members/account'));
  })
);

export default router;
