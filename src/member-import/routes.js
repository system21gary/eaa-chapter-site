import express from 'express';
import { fileURLToPath } from 'node:url';
import multer from 'multer';
import config from '../config.js';
import { transaction } from '../db/index.js';
import * as Users from '../models/users.js';
import { requireAdmin } from '../middleware/auth.js';
import { writeLimiter, uploadLimiter } from '../middleware/rate-limit.js';
import { asyncRoute } from '../middleware/errors.js';
import { verifyMultipartCsrf } from '../lib/csrf.js';
import { absoluteUrl } from '../middleware/base-path.js';
import { sendMail, inviteEmail } from '../lib/mailer.js';
import { audit } from '../lib/audit.js';
import { readSpreadsheet, ImportFileError } from './read-file.js';
import { checkRows, projectRows } from './validate-rows.js';

/**
 * ONE-OFF: loading the chapter's existing member list (the initial take-on).
 *
 *   /members/admin/import-members   administrators only
 *
 * Upload a CSV or .xlsx export of the contact list; every row is checked and
 * shown before anything is written; only rows that pass are imported, as
 * accounts with no password (the same as an invitation). Optionally each new
 * account is emailed an invitation to choose a password.
 *
 * Self-contained so it can be removed once the take-on is done. To remove:
 *   1. delete src/member-import/ and src/views/admin/member-import.njk
 *   2. delete the two lines marked "member-import" in src/app.js
 *   3. delete the "Import members" link marked in src/views/partials/nav.njk
 * Nothing else refers to it, and it added no database tables.
 */

const router = express.Router();
router.use(requireAdmin);

const MAX_BYTES = 2 * 1024 * 1024;
const BASE = '/members/admin/import-members';

const upload = multer({ storage: multer.memoryStorage(), limits: { fileSize: MAX_BYTES, files: 1, fields: 5 } });

function receiveFile(req, res, next) {
  upload.single('file')(req, res, (err) => {
    if (err) req.uploadProblem = err.code === 'LIMIT_FILE_SIZE' ? 'That file is over 2 MB. A member list is far smaller; is it the right file?' : 'That upload could not be read.';
    next();
  });
}

/** Which statuses to import: from the form, or null for the starting choice. */
function includeFrom(source) {
  if (source.filtered !== '1') return null;
  const raw = source.status;
  const list = raw === undefined ? [] : Array.isArray(raw) ? raw : [raw];
  return new Set(list.map((s) => String(s)));
}

function summarise(checked) {
  const considered = checked.rows.filter((r) => !r.excluded);
  return {
    total: checked.rows.length,
    excluded: checked.rows.length - considered.length,
    passing: considered.filter((r) => r.ok).length,
    failing: considered.filter((r) => !r.ok).length,
    warned: considered.filter((r) => r.ok && r.warnings.length).length,
  };
}

/* ------------------------------------------------------------- the page */

router.get('/', (req, res) => {
  const pending = req.session.memberImport;
  const result = req.session.memberImportResult ?? null;
  if (result) {
    delete req.session.memberImportResult;
  }
  let checked = null;
  let problem = null;
  let include = null;
  if (pending) {
    include = includeFrom(req.query);
    try {
      checked = checkRows(pending.rows, { include });
    } catch (err) {
      if (typeof err !== 'string') throw err;
      problem = err;
    }
  }
  res.render('admin/member-import.njk', {
    title: 'Import members',
    robots: 'noindex',
    pending,
    checked,
    problem,
    result,
    summary: checked ? summarise(checked) : null,
    includeList: checked ? checked.statuses.filter((s) => s.included).map((s) => s.name) : [],
    maxMb: MAX_BYTES / 1024 / 1024,
    inviteTtlDays: config.auth.inviteTtlDays,
  });
});

router.post(
  '/preview',
  writeLimiter,
  uploadLimiter,
  receiveFile,
  verifyMultipartCsrf,
  (req, res) => {
    const fail = (message) => {
      req.flash('error', message);
      return req.session.save(() => res.redirect(BASE));
    };
    if (req.uploadProblem) return fail(req.uploadProblem);
    if (!req.file) return fail('Choose a file to check.');
    let rows;
    try {
      rows = readSpreadsheet(req.file.buffer, req.file.originalname);
    } catch (err) {
      if (err instanceof ImportFileError) return fail(err.message);
      throw err;
    }
    let projected;
    try {
      projected = projectRows(rows); // headings found? Fail here rather than on the preview.
    } catch (err) {
      if (typeof err === 'string') return fail(err);
      throw err;
    }
    // Only the six columns used are kept, trimmed: the session is not a file store.
    req.session.memberImport = {
      fileName: String(req.file.originalname || 'upload').slice(0, 120),
      uploadedAt: new Date().toISOString(),
      columns: projected.columns,
      rows: projected.rows,
    };
    delete req.session.memberImportResult;
    audit(req, 'admin.member_import.checked', { detail: `${req.session.memberImport.fileName}: ${rows.filter((r) => r.length).length} rows` });
    return req.session.save(() => res.redirect(BASE));
  }
);

router.post('/discard', writeLimiter, (req, res) => {
  delete req.session.memberImport;
  req.flash('success', 'Discarded. Nothing was imported.');
  return req.session.save(() => res.redirect(BASE));
});

router.post(
  '/commit',
  writeLimiter,
  asyncRoute(async (req, res) => {
    const pending = req.session.memberImport;
    if (!pending) {
      req.flash('error', 'There is nothing waiting to import. Upload the file again.');
      return req.session.save(() => res.redirect(BASE));
    }
    // Checked again now, against the accounts as they are at this moment.
    const checked = checkRows(pending.rows, { include: includeFrom(req.body) });
    const passing = checked.rows.filter((r) => r.ok);
    if (!passing.length) {
      req.flash('error', 'No rows pass the checks, so nothing was imported.');
      return req.session.save(() => res.redirect(BASE));
    }

    const created = [];
    const skipped = [];
    transaction(() => {
      for (const r of passing) {
        if (Users.findByEmail(r.clean.email)) {
          skipped.push({ line: r.line, email: r.clean.email, reason: 'Already has an account.' });
          continue;
        }
        const user = Users.createUser({ ...r.clean, role: 'member', status: 'pending' });
        created.push({ line: r.line, id: user.id, email: user.email, name: `${user.first_name} ${user.last_name}`, firstName: user.first_name });
      }
    });

    let invited = 0;
    if (req.body.invite === '1') {
      for (const c of created) {
        const raw = Users.createInvite({ email: c.email, role: 'member', invitedBy: req.user.id, note: 'Member list import' });
        await sendMail({
          to: c.email,
          ...inviteEmail({
            name: c.firstName,
            link: absoluteUrl(`/invite/${raw}`),
            invitedBy: Users.displayName(req.user),
            ttlDays: config.auth.inviteTtlDays,
          }),
        });
        invited++;
      }
    }

    audit(req, 'admin.member_import.done', {
      detail: `${pending.fileName}: ${created.length} accounts created, ${invited} invited, ${checked.rows.filter((r) => !r.ok && !r.excluded).length} rows failed checks`,
    });
    delete req.session.memberImport;
    req.session.memberImportResult = {
      fileName: pending.fileName,
      created: created.map(({ line, id, email, name }) => ({ line, id, email, name })),
      skipped,
      failed: checked.rows.filter((r) => !r.ok && !r.excluded).map((r) => ({ line: r.line, name: `${r.raw.first} ${r.raw.last}`.trim(), email: r.raw.email, errors: r.errors })),
      excluded: checked.rows.filter((r) => r.excluded).length,
      invited,
    };
    return req.session.save(() => res.redirect(BASE));
  })
);

/** A made-up list with every kind of mistake, for trying the page (see make-sample.mjs). */
router.get('/sample.xlsx', (req, res) => {
  res.setHeader('Content-Type', 'application/vnd.openxmlformats-officedocument.spreadsheetml.sheet');
  res.setHeader('Content-Disposition', 'attachment; filename="sample-members-with-mistakes.xlsx"');
  res.sendFile(fileURLToPath(new URL('./sample-members.xlsx', import.meta.url)));
});

/** A blank sheet with the headings this page reads. */
router.get('/template.csv', (req, res) => {
  res.setHeader('Content-Type', 'text/csv; charset=utf-8');
  res.setHeader('Content-Disposition', 'attachment; filename="member-import-template.csv"');
  res.send('Status,First Name,Last Name,E-mail 1 - Value,Phone 1 - Value,EAA #\r\nActive - Dues Paid,Jane,Example,jane@yourmail.com,(518) 555-0100,123456\r\n');
});

export default router;
