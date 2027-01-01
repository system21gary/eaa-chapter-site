import express from 'express';
import multer from 'multer';
import config from '../config.js';
import { normaliseRichField } from '../lib/richtext.js';
import { absoluteUrl } from '../middleware/base-path.js';
import { all, get, run, nowIso } from '../db/index.js';
import * as Users from '../models/users.js';
import * as Events from '../models/events.js';
import * as Applications from '../models/applications.js';
import { requireAdmin, requireEditor } from '../middleware/auth.js';
import { writeLimiter, uploadLimiter } from '../middleware/rate-limit.js';
import { asyncRoute } from '../middleware/errors.js';
import { verifyMultipartCsrf } from '../lib/csrf.js';
import { validate, f, ValidationError } from '../lib/validate.js';
import { processImage, deleteImage, copyImage } from '../lib/images.js';
import { destroyUserSessions } from '../lib/session-store.js';
import {
  sendMail,
  inviteEmail,
  applicationDeclinedEmail,
  contactReplyEmail,
  recentOutbox,
  requeueMail,
  outboxHealth,
  dismissMail,
  dismissAllFailed,
  SUPPRESSED_ERROR,
} from '../lib/mailer.js';
import { recentAudit } from '../lib/audit.js';
import { systemInfo } from '../lib/sysinfo.js';
import { audit } from '../lib/audit.js';
import { suggestLocals } from '../lib/suggestions.js';
import * as EventUpdates from '../lib/event-updates.js';
import { buildReport, flushStats } from '../lib/stats.js';
import { columnChart } from '../lib/stats-chart.js';
import { parseTime } from '../../public/js/time-text.mjs';
import * as ApiKeys from '../models/api-keys.js';
import { radiusMiles } from '../lib/flyin-places.js';
import * as Senders from '../models/senders.js';
import { inboundEnabled } from '../lib/inbound.js';

const router = express.Router();
router.use(suggestLocals({ eventLocationOptions: ['events', 'location_name'] }));
const upload = multer({
  storage: multer.memoryStorage(),
  limits: { fileSize: config.uploads.maxBytes, files: 8, fields: 40 },
});

/* ============================ events (editors) ============================ */

router.get('/events', requireEditor, (req, res) => {
  res.render('admin/events.njk', {
    title: 'Manage events',
    robots: 'noindex',
    upcoming: Events.upcomingEvents({ limit: 50, includeDrafts: true }),
    past: Events.pastEvents({ limit: 50, includeDrafts: true }),
  });
});

const eventSchema = {
  title: f.string({ min: 4, max: 160, label: 'Title' }),
  summary: f.optionalString({ max: 400, label: 'Summary' }),
  body_md: f.optionalString({ max: 40000, label: 'Details' }),
  starts_at: f.datetime({ optional: false, label: 'Start' }),
  ends_at: f.datetime({ label: 'End' }),
  rain_date: f.datetime({ label: 'Rain date' }),
  all_day: f.bool(),
  location_name: f.optionalString({ max: 120, label: 'Location' }),
  address: f.optionalString({ max: 160, label: 'Address' }),
  city: f.optionalString({ max: 80, label: 'City' }),
  state: f.optionalString({ max: 2, label: 'State' }),
  zip: f.optionalString({ max: 10, label: 'ZIP' }),
  latitude: f.float({ min: -90, max: 90, label: 'Latitude' }),
  longitude: f.float({ min: -180, max: 180, label: 'Longitude' }),
  cost: f.optionalString({ max: 60, label: 'Cost' }),
  contact_name: f.optionalString({ max: 80, label: 'Contact name' }),
  contact_email: f.optionalString({ max: 254, label: 'Contact email' }),
  contact_phone: f.phone(),
  external_url: f.url({ label: 'External link' }),
  poster_alt: f.optionalString({ max: 200, label: 'Poster description' }),
  kind: f.enum(['chapter', 'fly-in', 'young-eagles', 'workshop', 'meeting', 'social'], {
    label: 'Type',
    fallback: 'chapter',
  }),
  status: f.enum(['draft', 'published', 'cancelled'], { label: 'Status', fallback: 'published' }),
  recap_md: f.optionalString({ max: 40000, label: 'Recap' }),
  attendance: f.int({ min: 0, max: 100000, optional: true, label: 'Attendance' }),
  reminders: f.enum(['off', 'day', 'week_and_day'], { label: 'Reminders', optional: true }),
  minutes_expected: f.bool(),
};

/**
 * The event form sends each of Starts and Ends as a date picker plus a typed
 * time ("7pm", "19:00"; see public/js/time-text.mjs). Join them into the
 * starts_at / ends_at text the schema reads as chapter time. A body without
 * the split fields (older forms, scripts) passes through unchanged.
 * Returns { body, errors } with any time errors keyed by starts_at / ends_at.
 */
function joinEventTimes(input) {
  if (!('starts_date' in input)) return { body: input, errors: {} };
  const body = { ...input };
  const errors = {};
  const allDay = Boolean(input.all_day);
  const startDate = String(input.starts_date ?? '').trim();
  const start = parseTime(input.starts_time);
  body.starts_at = '';
  if (!start.ok && !start.empty) errors.starts_at = `Start time: ${start.message}`;
  else if (startDate) {
    if (start.ok) body.starts_at = `${startDate}T${start.value}`;
    else if (allDay) body.starts_at = `${startDate}T00:00`;
    else errors.starts_at = 'Add a start time, or tick All-day event.';
  }
  const end = parseTime(input.ends_time);
  const endDate = String(input.ends_date ?? '').trim() || (end.ok ? startDate : '');
  body.ends_at = '';
  if (!end.ok && !end.empty) errors.ends_at = `End time: ${end.message}`;
  else if (endDate) {
    if (end.ok) body.ends_at = `${endDate}T${end.value}`;
    else if (allDay) body.ends_at = `${endDate}T00:00`;
    else errors.ends_at = 'Add an end time, or clear the end date.';
  }
  return { body, errors };
}

router.get('/events/new', requireEditor, (req, res) => {
  res.render('admin/event-edit.njk', {
    title: 'New event',
    robots: 'noindex',
    event: {
      status: 'published',
      kind: 'fly-in',
      location_name: `${config.site.airport.name} (${config.site.airport.ident})`,
      address: config.site.airport.street,
      city: config.site.airport.city,
      state: config.site.airport.state,
      zip: config.site.airport.zip,
      latitude: config.site.airport.latitude,
      longitude: config.site.airport.longitude,
      photos: [],
    },
    errors: {},
    isNew: true,
  });
});

/**
 * Opens the new-event form pre-filled from an existing event. The recap,
 * attendance and photos belong to that one occurrence and are left behind; the
 * poster can be reused (it is copied on save) or replaced.
 */
router.get('/events/:id/clone', requireEditor, (req, res, next) => {
  const source = Events.getEventById(req.params.id);
  if (!source) return next();
  const { id, slug, recap_md, recap_html, attendance, ...copy } = source;
  res.render('admin/event-edit.njk', {
    title: 'New event',
    robots: 'noindex',
    event: { ...copy, photos: [] },
    cloneOf: source,
    errors: {},
    isNew: true,
  });
});

router.get('/events/:id/edit', requireEditor, (req, res, next) => {
  const event = Events.getEventById(req.params.id);
  if (!event) return next();
  event.photos = Events.getEventBySlug(event.slug, { viewer: req.user })?.photos ?? [];
  res.render('admin/event-edit.njk', {
    title: `Edit: ${event.title}`,
    robots: 'noindex',
    event,
    errors: {},
    isNew: false,
    updates: EventUpdates.listUpdates(event.id),
    updateAudience: EventUpdates.audience(),
  });
});

/** Tells members about a change to an event, or that it is cancelled. Preview first; then send. */
router.post('/events/:id/update', requireEditor, writeLimiter, asyncRoute(async (req, res, next) => {
  const event = Events.getEventById(req.params.id);
  if (!event) return next();
  const back = (type, message) => {
    req.flash(type, message);
    return req.session.save(() => res.redirect(`/members/admin/events/${event.id}/edit#tell-members`));
  };
  let data;
  try {
    data = validate(req.body, {
      kind: f.enum(['update', 'cancelled'], { label: 'Kind of message' }),
      message: f.string({ min: 3, max: 1500, label: 'Message' }),
    });
  } catch (err) {
    if (err instanceof ValidationError) return back('error', Object.values(err.errors)[0]);
    throw err;
  }
  if (event.status === 'draft') return back('error', 'This event is still a draft, so members have not seen it. Publish it first.');

  if (req.body.action === 'preview') {
    await EventUpdates.sendPreview(event, data, req.user);
    return back('success', `A preview is on its way to ${req.user.email}.`);
  }
  const result = await EventUpdates.sendUpdate(event, data, req.user);
  if (!result.ok) return back('error', result.reason);
  audit(req, 'event.update.sent', { entity: 'event', entityId: event.id, detail: `${data.kind} to ${result.recipients}` });
  let note = '';
  if (data.kind === 'cancelled' && req.body.mark_cancelled === '1' && event.status !== 'cancelled') {
    run("UPDATE events SET status = 'cancelled', updated_at = ? WHERE id = ?", [nowIso(), event.id]);
    audit(req, 'event.updated', { entity: 'event', entityId: event.id, detail: `${event.title} (marked cancelled)` });
    note = ' The event is now marked cancelled, so no more reminders will go out for it.';
  }
  return back('success', `Sent to ${result.recipients} member${result.recipients === 1 ? '' : 's'}.${note}`);
}));

async function saveEventHandler(req, res, next) {
  const id = req.params.id ? Number(req.params.id) : null;
  const existing = id ? Events.getEventById(id) : null;
  if (id && !existing) return next();

  // Set when this form began as a clone of another event.
  const cloneOf = !id && req.body.clone_from ? Events.getEventById(req.body.clone_from) : null;

  let data;
  try {
    // Two rich fields on this form; normalise each before validating.
    const joined = joinEventTimes(normaliseRichField(normaliseRichField(req.body, 'body_md'), 'recap_md'));
    try {
      data = validate(joined.body, eventSchema);
    } catch (err) {
      if (err instanceof ValidationError) Object.assign(err.errors, joined.errors);
      throw err;
    }
    if (Object.keys(joined.errors).length) throw new ValidationError(joined.errors);
  } catch (err) {
    if (err instanceof ValidationError) {
      return res.status(400).render('admin/event-edit.njk', {
        title: id ? 'Edit event' : 'New event',
        robots: 'noindex',
        event: {
          ...(existing ?? {}),
          ...req.body,
          ...(cloneOf ? { poster_path: cloneOf.poster_path } : {}),
          photos: existing?.photos ?? [],
        },
        cloneOf,
        errors: err.errors,
        isNew: !id,
        updates: id ? EventUpdates.listUpdates(id) : [],
        updateAudience: EventUpdates.audience(),
      });
    }
    throw err;
  }

  const fields = {
    title: data.title,
    summary: data.summary,
    bodyMd: data.body_md,
    startsAt: data.starts_at,
    endsAt: data.ends_at,
    allDay: data.all_day,
    rainDate: data.rain_date,
    locationName: data.location_name,
    address: data.address,
    city: data.city,
    state: data.state,
    zip: data.zip,
    latitude: data.latitude,
    longitude: data.longitude,
    cost: data.cost,
    contactName: data.contact_name,
    contactEmail: data.contact_email,
    contactPhone: data.contact_phone,
    externalUrl: data.external_url,
    posterAlt: data.poster_alt,
    kind: data.kind,
    status: data.status,
    recapMd: data.recap_md,
    attendance: data.attendance,
    reminders: data.reminders,
    minutesExpected: data.minutes_expected,
  };

  const poster = req.files?.find((file) => file.fieldname === 'poster');
  if (poster) {
    const img = await processImage(poster.buffer, { folder: 'events' });
    fields.posterPath = img.fullPath;
    if (existing?.poster_path) await deleteImage(existing.poster_path);
  } else if (cloneOf?.poster_path && req.body.keep_poster === '1') {
    fields.posterPath = await copyImage(cloneOf.poster_path, { folder: 'events' });
  }

  const eventId = Events.saveEvent(fields, id);

  for (const file of req.files?.filter((file) => file.fieldname === 'photos') ?? []) {
    try {
      const img = await processImage(file.buffer, { folder: 'events' });
      Events.addPhoto(eventId, { fullPath: img.fullPath, thumbPath: img.thumbPath });
    } catch (err) {
      console.warn(`[events] skipped a photo: ${err.message}`);
    }
  }

  audit(req, id ? 'event.updated' : 'event.created', {
    entity: 'event',
    entityId: eventId,
    detail: cloneOf ? `${data.title} (cloned from #${cloneOf.id})` : data.title,
  });
  req.flash('success', 'Event saved.');
  return req.session.save(() => res.redirect('/members/admin/events'));
}

router.post(
  '/events/new',
  requireEditor,
  writeLimiter,
  uploadLimiter,
  upload.any(),
  verifyMultipartCsrf,
  asyncRoute(saveEventHandler)
);
router.post(
  '/events/:id/edit',
  requireEditor,
  writeLimiter,
  uploadLimiter,
  upload.any(),
  verifyMultipartCsrf,
  asyncRoute(saveEventHandler)
);

router.post('/events/:id/delete', requireEditor, writeLimiter, asyncRoute(async (req, res, next) => {
  const event = Events.getEventById(req.params.id);
  if (!event) return next();
  const photos = Events.deleteEvent(event.id);
  await deleteImage(
    event.poster_path,
    ...photos.flatMap((p) => [p.full_path, p.thumb_path])
  );
  audit(req, 'event.deleted', { entity: 'event', entityId: event.id, detail: event.title });
  req.flash('success', 'Event deleted.');
  return req.session.save(() => res.redirect('/members/admin/events'));
}));

router.post('/events/photos/:photoId/delete', requireEditor, writeLimiter, asyncRoute(async (req, res, next) => {
  const photo = Events.getPhoto(req.params.photoId);
  if (!photo) return next();
  Events.deletePhoto(photo.id);
  await deleteImage(photo.full_path, photo.thumb_path);
  req.flash('success', 'Photo removed.');
  return req.session.save(() => res.redirect(`/members/admin/events/${photo.event_id}/edit`));
}));

/* ============================= people (admin) ============================ */

/** Whole days left on an invitation, counting part of a day as a day. */
function inviteDaysLeft(expiresAt) {
  return Math.max(1, Math.ceil((new Date(expiresAt).getTime() - Date.now()) / 86400000));
}

/**
 * Open invitations for members who have not set a password yet, keyed by
 * member id, so the People tab can show "Invited · 13 days left" on the row
 * instead of a bare Re-invite button that gives no sign it was ever pressed.
 */
function openInvitesFor(members) {
  const open = Users.openInvitesByEmail();
  const out = {};
  for (const m of members) {
    if (m.password_set_at) continue;
    const row = open.get(String(m.email).toLowerCase());
    if (row) out[m.id] = { sentAt: row.sent_at, expiresAt: row.expires_at, daysLeft: inviteDaysLeft(row.expires_at) };
  }
  return out;
}

function peoplePage(extra = {}) {
  const members = Users.listMembers({});
  return {
    title: 'Manage members',
    robots: 'noindex',
    members,
    openInvites: openInvitesFor(members),
    invites: Users.pendingInvites(),
    errors: {},
    form: {},
    ...extra,
  };
}

router.get('/members', requireAdmin, (req, res) => {
  res.render('admin/members.njk', peoplePage());
});

router.post(
  '/members/invite',
  requireAdmin,
  writeLimiter,
  asyncRoute(async (req, res) => {
    let data;
    try {
      data = validate(req.body, {
        email: f.email(),
        first_name: f.string({ min: 1, max: 60, label: 'First name' }),
        last_name: f.string({ min: 1, max: 60, label: 'Last name' }),
        role: f.enum(['member', 'editor', 'admin'], { label: 'Role', fallback: 'member' }),
        note: f.optionalString({ max: 200, label: 'Note' }),
      });
    } catch (err) {
      if (err instanceof ValidationError) {
        return res.status(400).render('admin/members.njk', peoplePage({ errors: err.errors, form: req.body }));
      }
      throw err;
    }

    let user = Users.findByEmail(data.email);
    if (!user) {
      user = Users.createUser({
        email: data.email,
        firstName: data.first_name,
        lastName: data.last_name,
        role: data.role,
        status: 'pending',
      });
    }

    // The invite carries a reset token, so the admin never picks a password
    // for anyone -- there is no moment where a plaintext password exists on
    // the server or in an admin's hands.
    const raw = Users.createInvite({
      email: data.email,
      role: data.role,
      invitedBy: req.user.id,
      note: data.note,
    });

    await sendMail({
      to: data.email,
      ...inviteEmail({
        name: data.first_name,
        link: absoluteUrl(`/invite/${raw}`),
        invitedBy: Users.displayName(req.user),
        ttlDays: config.auth.inviteTtlDays,
      }),
    });

    audit(req, 'admin.invite.sent', { entity: 'user', entityId: user.id, detail: data.email });
    req.flash('success', `Invitation sent to ${data.email}.`);
    return req.session.save(() => res.redirect('/members/admin/members'));
  })
);

router.post('/members/:id/role', requireAdmin, writeLimiter, (req, res, next) => {
  const target = Users.findById(req.params.id);
  if (!target) return next();
  const role = ['member', 'editor', 'admin'].includes(req.body.role) ? req.body.role : null;
  if (!role) return next();

  // Guard against locking the chapter out of its own admin area.
  if (target.role === 'admin' && role !== 'admin' && Users.countAdmins() <= 1) {
    req.flash('error', 'That is the last administrator. Promote someone else first.');
    return req.session.save(() => res.redirect('/members/admin/members'));
  }

  Users.setRole(target.id, role);
  audit(req, 'admin.role.changed', { entity: 'user', entityId: target.id, detail: role });
  req.flash('success', `${Users.displayName(target)} is now ${role}.`);
  return req.session.save(() => res.redirect('/members/admin/members'));
});

/** Switches "copy this person on emails about <membership requests|contact messages>" on or off. */
router.post('/members/:id/cc', requireAdmin, writeLimiter, (req, res, next) => {
  const target = Users.findById(req.params.id);
  if (!target) return next();
  const kind = ['membership', 'contact'].includes(req.body.kind) ? req.body.kind : null;
  if (!kind) return next();
  const on = req.body.on === '1';
  // The People tab saves this in the background and shows its own toast.
  const background = req.get('x-requested-with') === 'fetch';
  if (!Users.setCc(target.id, kind, on)) {
    const message = 'Only editors and administrators can be copied on these emails.';
    if (background) return res.status(403).json({ ok: false, message });
    req.flash('error', message);
    return req.session.save(() => res.redirect('/members/admin/members'));
  }
  audit(req, 'admin.cc.changed', { entity: 'user', entityId: target.id, detail: `${kind}:${on ? 'on' : 'off'}` });
  const what = kind === 'membership' ? 'membership requests' : 'contact messages';
  const message = `${Users.displayName(target)} will ${on ? 'now' : 'no longer'} be copied on ${what}.`;
  if (background) return res.json({ ok: true, message });
  req.flash('success', message);
  return req.session.save(() => res.redirect('/members/admin/members'));
});

router.post('/members/:id/status', requireAdmin, writeLimiter, (req, res, next) => {
  const target = Users.findById(req.params.id);
  if (!target) return next();
  const status = ['active', 'suspended', 'pending'].includes(req.body.status)
    ? req.body.status
    : null;
  if (!status) return next();

  if (Number(target.id) === Number(req.user.id) && status !== 'active') {
    req.flash('error', 'You cannot suspend your own account.');
    return req.session.save(() => res.redirect('/members/admin/members'));
  }

  Users.setStatus(target.id, status);
  // Suspension must take effect immediately, not at session expiry.
  if (status !== 'active') destroyUserSessions(target.id);
  audit(req, 'admin.status.changed', { entity: 'user', entityId: target.id, detail: status });
  req.flash('success', `${Users.displayName(target)} is now ${status}.`);
  return req.session.save(() => res.redirect('/members/admin/members'));
});

const memberDetailsSchema = {
  first_name: f.string({ min: 1, max: 60, label: 'First name' }),
  last_name: f.string({ min: 1, max: 60, label: 'Last name' }),
  email: f.email(),
  phone: f.phone(),
  eaa_number: f.optionalString({ max: 20, label: 'EAA number' }),
};

function renderMemberEdit(res, target, { errors = {}, form = null, status = 200 } = {}) {
  return res.status(status).render('admin/member-edit.njk', {
    title: `Edit ${Users.displayName(target)}`,
    robots: 'noindex',
    member: target,
    form: form || target,
    errors,
    footprint: Users.memberFootprint(target.id),
  });
}

router.get('/members/:id/edit', requireAdmin, (req, res, next) => {
  const target = Users.findById(req.params.id);
  if (!target) return next();
  return renderMemberEdit(res, target);
});

router.post('/members/:id/edit', requireAdmin, writeLimiter, (req, res, next) => {
  const target = Users.findById(req.params.id);
  if (!target) return next();

  let data;
  try {
    data = validate(req.body, memberDetailsSchema);
  } catch (err) {
    if (err instanceof ValidationError) return renderMemberEdit(res, target, { errors: err.errors, form: req.body, status: 400 });
    throw err;
  }

  const clash = Users.findByEmail(data.email);
  if (clash && Number(clash.id) !== Number(target.id)) {
    return renderMemberEdit(res, target, {
      errors: { email: `${Users.displayName(clash)} already uses that address.` },
      form: req.body,
      status: 400,
    });
  }

  // Seat on the board. Blank means none. It opens the board's documents, not the site's admin pages.
  const office = String(req.body.office ?? target.board_role ?? '') || null;
  if (office && !Users.BOARD_ROLES[office]) {
    return renderMemberEdit(res, target, { errors: { office: 'Choose one of the listed offices.' }, form: req.body, status: 400 });
  }
  // Someone invited but not signed up yet (pending) can be given their seat now, so
  // the board can be set up before everyone has responded; the seat's access starts
  // when they set their password. A suspended member cannot take a new seat.
  if (office && office !== target.board_role && target.status === 'suspended') {
    return renderMemberEdit(res, target, {
      errors: { office: 'A suspended member cannot take a board seat. Reactivate them first.' },
      form: req.body,
      status: 400,
    });
  }

  const { emailChanged, before } = Users.adminUpdateDetails(target.id, {
    firstName: data.first_name,
    lastName: data.last_name,
    email: data.email,
    phone: data.phone,
    eaaNumber: data.eaa_number,
  });
  audit(req, 'admin.member.updated', {
    entity: 'user',
    entityId: target.id,
    detail: emailChanged ? `email ${before.email} -> ${data.email}` : 'details',
  });

  let officeNote = '';
  if (office !== (target.board_role ?? null)) {
    const released = Users.setBoardRole(target.id, office);
    audit(req, 'admin.office.changed', {
      entity: 'user',
      entityId: target.id,
      detail: `${office ?? 'none'}${released ? ` (released user ${released.id})` : ''}`,
    });
    officeNote = office
      ? ` Now ${Users.isSharedSeat(office) ? 'a ' : ''}${Users.BOARD_ROLES[office]}.`
      : ' No longer on the board.';
    if (released) officeNote += ` ${Users.displayName(released)} is no longer ${Users.BOARD_ROLES[office]}.`;
  }

  const name = `${data.first_name} ${data.last_name}`;
  if (emailChanged && !target.password_set_at) {
    req.flash(
      'success',
      `Saved. ${name}'s email is now ${data.email}. Any link already sent to the old address no longer ` +
        'works; use Re-invite to send a fresh one.' + officeNote
    );
  } else if (emailChanged) {
    req.flash('success', `Saved. ${name} now signs in with ${data.email}; their password is unchanged.${officeNote}`);
  } else {
    req.flash('success', `Saved ${name}.${officeNote}`);
  }
  return req.session.save(() => res.redirect('/members/admin/members'));
});

router.post(
  '/members/:id/delete',
  requireAdmin,
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const target = Users.findById(req.params.id);
    if (!target) return next();

    if (Number(target.id) === Number(req.user.id)) {
      req.flash('error', 'You cannot remove your own account. Ask another administrator.');
      return req.session.save(() => res.redirect(`/members/admin/members/${target.id}/edit`));
    }
    if (target.role === 'admin' && target.status === 'active' && Users.countAdmins() <= 1) {
      req.flash('error', 'That is the last administrator. Promote someone else first.');
      return req.session.save(() => res.redirect(`/members/admin/members/${target.id}/edit`));
    }
    // A deliberate second step, checked here rather than trusted to a
    // browser dialog that a script or a stray double-click can skip.
    if (req.body.confirm !== 'remove') {
      req.flash('error', 'Tick the box to confirm, then press Remove.');
      return req.session.save(() => res.redirect(`/members/admin/members/${target.id}/edit`));
    }

    const footprint = Users.memberFootprint(target.id);
    const { user, files } = Users.deleteMember(target.id);
    // Files go only after the database change has committed: a failure here
    // leaves an unused file behind, never a record pointing at nothing.
    await deleteImage(...files);
    audit(req, 'admin.member.deleted', {
      entity: 'user',
      entityId: user.id,
      detail: `${user.email} (${footprint.tools} tools, ${footprint.builds} builds)`,
    });
    req.flash('success', `${Users.displayName(user)} has been removed.`);
    return req.session.save(() => res.redirect('/members/admin/members'));
  })
);

router.post(
  '/members/:id/resend',
  requireAdmin,
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const target = Users.findById(req.params.id);
    if (!target) return next();
    const raw = Users.createInvite({
      email: target.email,
      role: target.role,
      invitedBy: req.user.id,
    });
    await sendMail({
      to: target.email,
      ...inviteEmail({
        name: target.first_name,
        link: absoluteUrl(`/invite/${raw}`),
        invitedBy: Users.displayName(req.user),
        ttlDays: config.auth.inviteTtlDays,
      }),
    });
    audit(req, 'admin.invite.resent', { entity: 'user', entityId: target.id });
    const message = `New invitation sent to ${target.email}.`;
    // The People tab sends this in the background and marks the row, so the
    // page does not reload and you do not lose your place in the list.
    if (req.get('x-requested-with') === 'fetch') {
      return res.json({ ok: true, message, daysLeft: config.auth.inviteTtlDays });
    }
    req.flash('success', message);
    // Without JavaScript, land back on the same row.
    return req.session.save(() => res.redirect(`/members/admin/members#member-${target.id}`));
  })
);

/* ====================== membership applications (admin) ================= */

router.get('/applications', requireAdmin, (req, res) => {
  res.render('admin/applications.njk', {
    title: 'Membership requests',
    robots: 'noindex',
    applications: Applications.listApplications(),
    pending: Applications.pendingCount(),
  });
});

/**
 * Approving creates the account and sends an invitation. Note what it does
 * *not* do: it never sets a password. The applicant follows the same one-time
 * link every other member does, so an administrator never handles a
 * credential.
 */
router.post(
  '/applications/:id/approve',
  requireAdmin,
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const application = Applications.getApplication(req.params.id);
    if (!application) return next();
    if (application.status !== 'pending') {
      req.flash('error', 'That request has already been dealt with.');
      return req.session.save(() => res.redirect('/members/admin/applications'));
    }

    const role = ['member', 'editor'].includes(req.body.role) ? req.body.role : 'member';
    const note = String(req.body.note ?? '').slice(0, 500) || null;

    let user = Users.findByEmail(application.email);
    if (!user) {
      user = Users.createUser({
        email: application.email,
        firstName: application.first_name,
        lastName: application.last_name,
        role,
        status: 'pending',
        phone: application.phone,
        eaaNumber: application.eaa_number,
        aircraft: application.aircraft,
        homeBase: application.home_base,
      });
    }

    const raw = Users.createInvite({
      email: application.email,
      role,
      invitedBy: req.user.id,
      note: 'Approved membership request',
    });

    await sendMail({
      to: application.email,
      ...inviteEmail({
        name: application.first_name,
        link: absoluteUrl(`/invite/${raw}`),
        invitedBy: Users.displayName(req.user),
        ttlDays: config.auth.inviteTtlDays,
      }),
    });

    Applications.markReviewed(application.id, {
      status: 'approved',
      reviewerId: req.user.id,
      note,
      userId: user.id,
    });

    audit(req, 'application.approved', {
      entity: 'membership_application',
      entityId: application.id,
      detail: application.email,
    });
    req.flash('success', `Approved. ${application.first_name} has an invitation to set a password.`);
    return req.session.save(() => res.redirect('/members/admin/applications'));
  })
);

router.post(
  '/applications/:id/decline',
  requireAdmin,
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const application = Applications.getApplication(req.params.id);
    if (!application) return next();
    if (application.status !== 'pending') {
      req.flash('error', 'That request has already been dealt with.');
      return req.session.save(() => res.redirect('/members/admin/applications'));
    }

    const note = String(req.body.note ?? '').slice(0, 500) || null;
    const notify = req.body.notify === '1';

    if (notify) {
      await sendMail({
        to: application.email,
        ...applicationDeclinedEmail({ name: application.first_name, note }),
      });
    }

    Applications.markReviewed(application.id, {
      status: 'declined',
      reviewerId: req.user.id,
      note,
    });

    audit(req, 'application.declined', {
      entity: 'membership_application',
      entityId: application.id,
    });
    req.flash('success', notify ? 'Declined, and they have been told.' : 'Declined quietly.');
    return req.session.save(() => res.redirect('/members/admin/applications'));
  })
);

router.post(
  '/applications/:id/archive',
  requireAdmin,
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const application = Applications.getApplication(req.params.id);
    if (!application || application.archived_at) return next();
    if (application.status === 'pending') {
      req.flash('error', 'Approve or decline that request before removing it.');
      return req.session.save(() => res.redirect('/members/admin/applications'));
    }

    Applications.archiveApplication(application.id, req.user.id);
    audit(req, 'application.archived', {
      entity: 'membership_application',
      entityId: application.id,
    });
    req.flash('success', 'Removed from this list. The record is kept.');
    return req.session.save(() => res.redirect('/members/admin/applications'));
  })
);

/* ============================ inbox & logging =========================== */

/** j***@example.com -- enough to tell messages apart, not enough to copy. */
function maskEmail(address) {
  const [local = '', domain = ''] = String(address).split('@');
  return `${local.slice(0, 1)}***@${domain}`;
}

function renderMessages(req, res, { status = 200, draft = null, error = null } = {}) {
  const filter = ['waiting', 'handled', 'all'].includes(req.query.filter) ? req.query.filter : 'all';
  const counts = get(
    `SELECT COUNT(*) AS total,
            SUM(handled_at IS NULL) AS waiting,
            SUM(handled_at IS NOT NULL) AS handled
       FROM contact_messages WHERE archived_at IS NULL`
  );
  const where = { waiting: 'AND m.handled_at IS NULL', handled: 'AND m.handled_at IS NOT NULL', all: '' }[filter];
  const messages = all(
    `SELECT m.*, h.first_name AS handler_first, h.last_name AS handler_last
       FROM contact_messages m
       LEFT JOIN users h ON h.id = m.handled_by
      WHERE m.archived_at IS NULL ${where}
      ORDER BY m.handled_at IS NULL DESC, m.id DESC
      LIMIT 200`
  ).map((m) => ({
    ...m,
    email_masked: maskEmail(m.email),
    domain: String(m.email).split('@')[1] ?? '',
    domainBlockable: !BIG_MAIL_DOMAINS.has(String(m.email).split('@')[1]?.toLowerCase()),
    replies: all(
      `SELECT r.*, u.first_name AS sender_first, u.last_name AS sender_last
         FROM contact_replies r LEFT JOIN users u ON u.id = r.sent_by
        WHERE r.message_id = ? ORDER BY r.id`,
      [m.id]
    ),
  }));
  res.status(status).render('admin/messages.njk', {
    title: 'Contact messages',
    robots: 'noindex',
    messages,
    blocks: Senders.listBlocks(),
    drops: Senders.recentDrops(30).map((d) => ({ ...d, sender_masked: maskEmail(d.sender), reason: Senders.OUTCOMES[d.outcome] ?? d.outcome })),
    outcomes: Senders.OUTCOMES,
    inboundOn: inboundEnabled(),
    inboundAddresses: config.inbound.addresses,
    blockError: req.blockError ?? null,
    limits: { perHour: config.inbound.maxPerHour, perDay: config.inbound.maxPerDay },
    filter,
    counts: { total: counts.total ?? 0, waiting: counts.waiting ?? 0, handled: counts.handled ?? 0 },
    draft,
    error,
    canReply: true,
  });
}

router.get('/messages', requireEditor, (req, res) => renderMessages(req, res));

function openMessage(id) {
  return get('SELECT * FROM contact_messages WHERE id = ? AND archived_at IS NULL', [Number(id)]);
}

router.post('/messages/:id/handled', requireEditor, writeLimiter, (req, res, next) => {
  const message = openMessage(req.params.id);
  if (!message) return next();
  if (!message.handled_at) {
    run('UPDATE contact_messages SET handled_at = ?, handled_by = ? WHERE id = ?', [
      nowIso(),
      req.user.id,
      message.id,
    ]);
    audit(req, 'contact.handled', { entity: 'contact_message', entityId: message.id });
  }
  req.flash('success', 'Marked as handled.');
  return req.session.save(() => res.redirect('/members/admin/messages'));
});

router.post('/messages/:id/reopen', requireEditor, writeLimiter, (req, res, next) => {
  const message = openMessage(req.params.id);
  if (!message) return next();
  run('UPDATE contact_messages SET handled_at = NULL, handled_by = NULL WHERE id = ?', [message.id]);
  audit(req, 'contact.reopened', { entity: 'contact_message', entityId: message.id });
  req.flash('success', 'Moved back to needs a reply.');
  return req.session.save(() => res.redirect('/members/admin/messages'));
});

/**
 * Replies go out from the chapter's address, so an officer's own mailbox is
 * never exposed to the visitor -- and the visitor's address is never shown to
 * the officer in full. Sending a reply also marks the message handled.
 */
router.post(
  '/messages/:id/reply',
  requireEditor,
  writeLimiter,
  asyncRoute(async (req, res, next) => {
    const message = openMessage(req.params.id);
    if (!message) return next();

    const body = String(req.body.body ?? '').replace(/\r\n/g, '\n').trim();
    if (body.length < 2 || body.length > 5000) {
      return renderMessages(req, res, {
        status: 400,
        draft: { id: message.id, body },
        error: body.length < 2 ? 'Write a reply first.' : 'Replies are limited to 5,000 characters.',
      });
    }

    await sendMail({
      to: message.email,
      ...contactReplyEmail({
        name: message.name.split(' ')[0],
        topic: message.topic,
        body,
        signedBy: req.user.first_name,
        original: message.message,
      }),
    });

    run(
      'INSERT INTO contact_replies (message_id, sent_by, body, created_at) VALUES (?, ?, ?, ?)',
      [message.id, req.user.id, body, nowIso()]
    );
    if (!message.handled_at) {
      run('UPDATE contact_messages SET handled_at = ?, handled_by = ? WHERE id = ?', [
        nowIso(),
        req.user.id,
        message.id,
      ]);
    }
    // The text of the reply is deliberately left out of the audit log.
    audit(req, 'contact.replied', { entity: 'contact_message', entityId: message.id });
    req.flash('success', 'Reply sent.');
    return req.session.save(() => res.redirect('/members/admin/messages'));
  })
);

router.post('/messages/:id/archive', requireEditor, writeLimiter, (req, res, next) => {
  const message = openMessage(req.params.id);
  if (!message) return next();
  if (!message.handled_at) {
    req.flash('error', 'Reply to or mark that message handled before removing it.');
    return req.session.save(() => res.redirect('/members/admin/messages'));
  }
  run('UPDATE contact_messages SET archived_at = ?, archived_by = ? WHERE id = ?', [
    nowIso(),
    req.user.id,
    message.id,
  ]);
  audit(req, 'contact.archived', { entity: 'contact_message', entityId: message.id });
  req.flash('success', 'Removed from this list. The record is kept.');
  return req.session.save(() => res.redirect('/members/admin/messages'));
});

/* ======================= blocked senders (editors) ======================= */

// Whole-domain blocks for these would shut out most of the public.
const BIG_MAIL_DOMAINS = new Set([
  'gmail.com', 'googlemail.com', 'outlook.com', 'hotmail.com', 'live.com', 'msn.com', 'yahoo.com',
  'icloud.com', 'me.com', 'mac.com', 'aol.com', 'comcast.net', 'verizon.net', 'att.net',
  'proton.me', 'protonmail.com', 'gmx.com', 'mail.com', 'zoho.com', 'charter.net', 'spectrum.net',
]);

function blockPattern(raw) {
  const pattern = Senders.parsePattern(raw);
  if (!pattern) return { error: 'Enter an email address (name@example.com) or a domain (@example.com).' };
  if (pattern.startsWith('@') && BIG_MAIL_DOMAINS.has(pattern.slice(1))) {
    return { error: `Blocking all of ${pattern} would shut out everyone who uses it. Block the one address instead.` };
  }
  const own = new Set(config.inbound.addresses.map((a) => a.split('@')[1]));
  if (pattern.startsWith('@') && own.has(pattern.slice(1))) return { error: 'That is the chapter\'s own domain.' };
  return { pattern };
}

/** Blocks the sender of a message (or their whole domain) and clears the message from the list. */
router.post('/messages/:id/block', requireEditor, writeLimiter, (req, res, next) => {
  const message = openMessage(req.params.id);
  if (!message) return next();
  const address = Senders.normalize(message.email);
  const raw = req.body.scope === 'domain' ? `@${address.split('@')[1] ?? ''}` : address;
  const { pattern, error } = blockPattern(raw);
  if (error) {
    req.flash('error', error);
    return req.session.save(() => res.redirect('/members/admin/messages'));
  }
  const row = Senders.addBlock(pattern, { reason: `From the inbox (message ${message.id})`, userId: req.user.id });
  const ts = nowIso();
  run(
    `UPDATE contact_messages SET handled_at = COALESCE(handled_at, ?), handled_by = COALESCE(handled_by, ?),
            archived_at = ?, archived_by = ? WHERE id = ?`,
    [ts, req.user.id, ts, req.user.id, message.id]
  );
  audit(req, 'sender.blocked', { entity: 'sender_blocklist', entityId: row.id, detail: pattern });
  req.flash('success', `Blocked ${pattern.startsWith('@') ? `everyone at ${pattern}` : 'that sender'}. The message is removed from the list; Unblock is at the bottom of this page.`);
  return req.session.save(() => res.redirect('/members/admin/messages'));
});

router.post('/senders/block', requireEditor, writeLimiter, (req, res) => {
  const { pattern, error } = blockPattern(req.body.pattern);
  if (error) {
    req.blockError = { message: error, value: String(req.body.pattern ?? '').slice(0, 254) };
    return renderMessages(req, res, { status: 400 });
  }
  const row = Senders.addBlock(pattern, { reason: String(req.body.reason ?? '').trim() || 'Added by hand', userId: req.user.id });
  audit(req, 'sender.blocked', { entity: 'sender_blocklist', entityId: row.id, detail: pattern });
  req.flash('success', `Blocked ${pattern}.`);
  return req.session.save(() => res.redirect('/members/admin/messages#blocked-senders'));
});

router.post('/senders/:id/unblock', requireEditor, writeLimiter, (req, res, next) => {
  const row = Senders.removeBlock(req.params.id);
  if (!row) return next();
  audit(req, 'sender.unblocked', { entity: 'sender_blocklist', entityId: row.id, detail: row.pattern });
  req.flash('success', `Unblocked ${row.pattern}.`);
  return req.session.save(() => res.redirect('/members/admin/messages#blocked-senders'));
});

/* ================================ site stats ============================== */

router.get('/stats', requireAdmin, (req, res) => {
  const days = [7, 30, 90].includes(Number(req.query.days)) ? Number(req.query.days) : 30;
  flushStats(); // include what is still waiting in memory
  const report = buildReport(days);
  res.render('admin/stats.njk', {
    title: 'Site stats',
    robots: 'noindex',
    report,
    days,
    charts: {
      visitors: columnChart(report.daily, 'visitorViews', { noun: 'page views' }),
      members: columnChart(report.daily, 'memberViews', { noun: 'page views' }),
    },
    exampleLink: absoluteUrl('/events?src=poster'),
  });
});

/** What happened to a queued message, as one word the templates can switch on. */
function mailState(m) {
  if (m.sent_at) return 'sent';
  if (m.error === SUPPRESSED_ERROR) return 'skipped';
  if (m.error && m.next_attempt_at) return 'retrying';
  if (m.error && m.dismissed_at) return 'dismissed';
  if (m.error) return 'failed';
  if (m.next_attempt_at) return 'queued';
  return 'held';
}

router.get('/log', requireAdmin, (req, res) => {
  res.render('admin/log.njk', {
    title: 'Activity log',
    robots: 'noindex',
    entries: recentAudit(200),
    outbox: recentOutbox(50).map((m) => ({ ...m, state: mailState(m) })),
    mailHealth: outboxHealth(),
    mailLive: config.mail.transport === 'smtp',
    sys: systemInfo(),
  });
});

/**
 * One queued message: who it was for, when, and what happened to it.
 *
 * The body is shown only outside production, or with ALLOW_OUTBOX_VIEW=1.
 * During setup (before SMTP exists) an admin needs to read the invite and
 * reset links the site generated, but those bodies contain live tokens, so a
 * production site keeps them to itself. The rest -- recipient, subject,
 * status, the delivery error -- reveals nothing and is what an admin needs to
 * decide between Retry and Dismiss, so it is always shown. (This page used to
 * refuse outright in production, which made every link in the mail queue an
 * error page.)
 */
router.get('/log/mail/:id', requireAdmin, (req, res, next) => {
  const mail = get('SELECT * FROM email_outbox WHERE id = ?', [Number(req.params.id)]);
  if (!mail) return next();
  const showBody = !config.isProd || process.env.ALLOW_OUTBOX_VIEW === '1';
  if (showBody) audit(req, 'admin.outbox.viewed', { entity: 'email', entityId: mail.id });
  res.render('admin/mail.njk', {
    title: 'Queued message',
    robots: 'noindex',
    mail: showBody ? mail : { ...mail, body_text: null, body_html: null },
    state: mailState(mail),
    showBody,
  });
});

/**
 * Accept a failed message without retrying it, so it stops being reported.
 *
 * For mail that will never go through and does not need to: a sample address
 * while the site is being tried out, or a typo already corrected on the
 * member's record. The row and its error are kept as a record.
 */
router.post('/log/mail/dismiss-failed', requireAdmin, writeLimiter, (req, res) => {
  const n = dismissAllFailed(req.user.id);
  if (n) {
    audit(req, 'admin.outbox.dismissed', { entity: 'email', detail: `${n} failed message(s)` });
    req.flash('success', `Dismissed ${n} failed message${n === 1 ? '' : 's'}. Only new failures will be reported.`);
  } else {
    req.flash('error', 'There were no failed messages to dismiss.');
  }
  return req.session.save(() => res.redirect('/members/admin/log'));
});

router.post('/log/mail/:id/dismiss', requireAdmin, writeLimiter, (req, res) => {
  if (dismissMail(req.params.id, req.user.id)) {
    audit(req, 'admin.outbox.dismissed', { entity: 'email', entityId: Number(req.params.id) });
    req.flash('success', 'Dismissed. It will no longer be reported as a problem.');
  } else {
    req.flash('error', 'That message is not a failed delivery, or was already dismissed.');
  }
  return req.session.save(() => res.redirect('/members/admin/log'));
});

/**
 * Try a failed message again.
 *
 * Separate from the view route above, and not gated on ALLOW_OUTBOX_VIEW,
 * because retrying reveals nothing: it needs the id and shows no body. Which
 * matters, since the common case is fixing an SMTP setting in production and
 * wanting the invitation that bounced off it to go out now.
 */
router.post('/log/mail/:id/retry', requireAdmin, writeLimiter, (req, res) => {
  const ok = requeueMail(req.params.id);
  if (ok) {
    audit(req, 'admin.outbox.requeued', { entity: 'email', entityId: Number(req.params.id) });
    req.flash(
      'success',
      config.mail.transport === 'smtp'
        ? 'Back in the queue — it will go out within the minute.'
        : 'Queued, but MAIL_TRANSPORT is still "outbox", so nothing will be delivered.'
    );
  } else {
    req.flash('error', 'That message was already sent, or no longer exists.');
  }
  return req.session.save(() => res.redirect('/members/admin/log'));
});

/* -------------------------------------------------------------- API keys */
// Keys for programs that post to /api (src/routes/api.js), e.g. an editor's
// own AI assistant adding fly-ins it found. Admins only.

/**
 * Administrators see every key. The President, who need not be one, can make and
 * revoke their own newsletter keys: only the maker ever sees a key, so nobody else
 * can hold one that approves the newsletter.
 */
function requireKeyKeeper(req, res, next) {
  if (!req.user || req.user.role === 'admin' || !Users.canApproveNewsletter(req.user)) return requireAdmin(req, res, next);
  return next();
}
const keyScopesFor = (user) => (user.role === 'admin' ? Object.keys(ApiKeys.SCOPES) : ['newsletter']);

function renderApiKeys(req, res, { newKey = null, form = {}, errors = {}, status = 200 } = {}) {
  const keys = ApiKeys.listKeys({ ownerId: req.user.role === 'admin' ? null : req.user.id });
  return res.status(status).render('admin/api-keys.njk', {
    title: 'API keys',
    robots: 'noindex',
    keys,
    revokedCount: keys.filter((k) => k.revoked_at).length,
    scopes: keyScopesFor(req.user).map((value) => ({ value, label: ApiKeys.SCOPES[value] })),
    scopeLabels: ApiKeys.SCOPES,
    isAdmin: req.user.role === 'admin',
    isPresident: Users.canApproveNewsletter(req.user),
    newKey,
    form,
    errors,
    apiBase: absoluteUrl('/api'),
    // Under a path prefix the site is a preview behind its host's own sign-in
    // (the CoderFlow proxy): outside programs are stopped there, before the API.
    behindPrefix: Boolean(config.basePath),
    radius: radiusMiles(),
  });
}

router.get('/api-keys', requireKeyKeeper, (req, res) => renderApiKeys(req, res));

router.post('/api-keys', requireKeyKeeper, writeLimiter, (req, res) => {
  let data;
  try {
    data = validate(req.body, {
      name: f.string({ min: 2, max: 60, label: 'Name' }),
      scope: f.enum(keyScopesFor(req.user), { label: 'Purpose', fallback: keyScopesFor(req.user)[0] }),
    });
  } catch (err) {
    if (err instanceof ValidationError) return renderApiKeys(req, res, { form: req.body, errors: err.errors, status: 400 });
    throw err;
  }
  const { id, key } = ApiKeys.createKey(data.name, req.user, data.scope);
  audit(req, 'api_key.created', { entity: 'api_key', entityId: id, detail: `${data.name} (${data.scope})` });
  // Rendered, not redirected: the key is shown this once and never stored where it could be read back.
  res.setHeader('Cache-Control', 'no-store');
  return renderApiKeys(req, res, { newKey: { id, name: data.name, key } });
});

router.post('/api-keys/:id/revoke', requireKeyKeeper, writeLimiter, (req, res, next) => {
  const key = ApiKeys.getKey(req.params.id);
  if (!key || (req.user.role !== 'admin' && key.created_by !== req.user.id)) return next();
  ApiKeys.revokeKey(key.id);
  audit(req, 'api_key.revoked', { entity: 'api_key', entityId: key.id, detail: key.name });
  req.flash('success', `Revoked "${key.name}". Anything using it has stopped working.`);
  return req.session.save(() => res.redirect('/members/admin/api-keys'));
});

/** Deletes revoked keys and logs each one, so the log still says what they were. */
function deleteRevoked(req, keys) {
  const gone = keys.filter((key) => ApiKeys.deleteRevokedKey(key.id));
  for (const key of gone) audit(req, 'api_key.deleted', { entity: 'api_key', entityId: key.id, detail: key.name });
  return gone.length;
}

router.post('/api-keys/:id/delete', requireKeyKeeper, writeLimiter, (req, res, next) => {
  const key = ApiKeys.getKey(req.params.id);
  if (!key || (req.user.role !== 'admin' && key.created_by !== req.user.id)) return next();
  if (deleteRevoked(req, [key])) req.flash('success', `Deleted "${key.name}".`);
  else req.flash('error', `"${key.name}" is still in use. Revoke it before deleting it.`);
  return req.session.save(() => res.redirect('/members/admin/api-keys'));
});

// The same keys the page shows: all of them for an administrator, their own for the President.
router.post('/api-keys/delete-revoked', requireKeyKeeper, writeLimiter, (req, res) => {
  const n = deleteRevoked(req, ApiKeys.listKeys({ ownerId: req.user.role === 'admin' ? null : req.user.id }));
  req.flash('success', n ? `Deleted ${n} revoked key${n === 1 ? '' : 's'}.` : 'There were no revoked keys to delete.');
  return req.session.save(() => res.redirect('/members/admin/api-keys'));
});

export default router;
