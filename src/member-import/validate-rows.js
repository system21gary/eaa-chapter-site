import { all } from '../db/index.js';
import { formatPhone } from '../lib/phone.js';

/**
 * Checks every row of a member list before anything is written.
 *
 * Each row comes back with:
 *   ok        true when it can be imported
 *   errors    reasons it cannot (it is skipped)
 *   warnings  things corrected or dropped along the way (it is still imported)
 *   clean     the values that would be stored
 *
 * Nothing here writes to the database; it is run once for the preview and
 * again, against the database as it is then, at the moment of import.
 */

/** Spreadsheet headings this page understands, by what they contain. */
const COLUMN_MATCHERS = [
  ['status', (h) => h.includes('status')],
  ['first', (h) => h.includes('first') || h === 'given name' || h === 'forename'],
  ['last', (h) => h.includes('last') || h.includes('surname') || h === 'family name'],
  ['email', (h) => h.includes('mail')],
  ['phone', (h) => h.includes('phone') || h.includes('mobile') || h === 'cell'],
  ['eaa', (h) => h.includes('eaa')],
];

/**
 * Finds the heading row (one of the first five with first name, last name and
 * email headings) and maps each field to its column. Throws a sentence if the
 * sheet does not have them.
 */
export function mapColumns(rows) {
  for (let r = 0; r < Math.min(rows.length, 5); r++) {
    const headings = rows[r].map((h) => String(h ?? '').trim().toLowerCase().replace(/\s+/g, ' '));
    const map = {};
    headings.forEach((h, i) => {
      if (!h) return;
      for (const [field, test] of COLUMN_MATCHERS) {
        if (map[field] === undefined && test(h)) {
          map[field] = i;
          break;
        }
      }
    });
    if (map.first !== undefined && map.last !== undefined && map.email !== undefined) {
      return { headerRow: r, map, headings: rows[r] };
    }
  }
  throw 'Could not find the heading row. The sheet needs columns headed First Name, Last Name and E-mail (Status, Phone and EAA # are used if present).';
}

/** The headings rows are rewritten under when only the used columns are kept. */
const CANONICAL = { status: 'Status', first: 'First Name', last: 'Last Name', email: 'E-mail', phone: 'Phone', eaa: 'EAA #' };

/**
 * Keeps only the columns this page reads, under standard headings, with every
 * row in its original position (so row numbers still match the spreadsheet).
 * Returns { rows, columns } where columns are the sheet's own headings.
 */
export function projectRows(rows) {
  const { headerRow, map, headings } = mapColumns(rows);
  const fields = Object.keys(CANONICAL);
  const out = rows.map((row, i) => {
    if (i < headerRow) return [];
    if (i === headerRow) return fields.map((k) => CANONICAL[k]);
    if (!row.length) return [];
    return fields.map((k) => (map[k] === undefined ? '' : String(row[map[k]] ?? '').slice(0, 200)));
  });
  return { rows: out, columns: Object.fromEntries(Object.entries(map).map(([k, i]) => [k, String(headings[i])])) };
}

/* ---------------------------------------------------------------- emails */

// Deliberately stricter than the sign-up form: these addresses come from a
// list typed by hand over years, so anything unusual is worth a look.
const EMAIL_RE = /^[a-z0-9](?:[a-z0-9._%+'-]{0,62}[a-z0-9_'-])?@(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z]{2,24}$/;

/** Common slips in the big providers' names. */
const DOMAIN_TYPOS = {
  'gmial.com': 'gmail.com', 'gmai.com': 'gmail.com', 'gmal.com': 'gmail.com', 'gamil.com': 'gmail.com',
  'gnail.com': 'gmail.com', 'gmail.co': 'gmail.com', 'gmail.con': 'gmail.com', 'gmail.cm': 'gmail.com',
  'gmail.om': 'gmail.com', 'gmaill.com': 'gmail.com', 'googlemail.co': 'googlemail.com',
  'hotmial.com': 'hotmail.com', 'hotmal.com': 'hotmail.com', 'hotmail.co': 'hotmail.com', 'hotmail.con': 'hotmail.com',
  'yahooo.com': 'yahoo.com', 'yaho.com': 'yahoo.com', 'yahoo.co': 'yahoo.com', 'yahoo.con': 'yahoo.com',
  'outlok.com': 'outlook.com', 'outlook.co': 'outlook.com', 'aol.co': 'aol.com', 'aol.con': 'aol.com',
  'icloud.co': 'icloud.com', 'iclod.com': 'icloud.com', 'verizon.ner': 'verizon.net', 'verizon.met': 'verizon.net',
  'comcast.ner': 'comcast.net', 'nycap.rr.co': 'nycap.rr.com',
};

export function checkEmail(raw) {
  let v = String(raw ?? '').trim().toLowerCase().replace(/^mailto:/, '');
  if (!v) return { error: 'No email address.' };
  if (/[\s,;]/.test(v) && v.split(/[\s,;]+/).filter((p) => p.includes('@')).length > 1) {
    return { error: 'More than one address in the cell. Keep one and add the other by hand later.' };
  }
  if (/\s/.test(v)) return { error: `"${raw}" has a space in it. Correct it in the sheet; the site will not guess.` };
  if (v.length > 254 || !EMAIL_RE.test(v) || v.includes('..')) return { error: `"${raw}" is not a valid email address.` };
  const domain = v.split('@')[1];
  if (DOMAIN_TYPOS[domain]) return { error: `"${domain}" looks like a typo for ${DOMAIN_TYPOS[domain]}.` };
  if (/\.(test|invalid|localhost|local|example)$/.test(domain)) return { error: `"${v}" is not a real address.` };
  return { value: v };
}

/* ----------------------------------------------------------------- names */

const NAME_RE = /^[\p{L}\p{M}][\p{L}\p{M}' .-]*$/u;

/** "o'BRIEN-smith" -> "O'Brien-Smith". Only used when a name is all one case. */
function titleCase(name) {
  return name.toLowerCase().replace(/(^|[\s'-])(\p{L})/gu, (m, sep, ch) => sep + ch.toUpperCase()).replace(/\bMc(\p{L})/gu, (m, ch) => `Mc${ch.toUpperCase()}`);
}

export function checkName(raw, label) {
  let v = String(raw ?? '')
    .replace(/[‘’ʼ]/g, "'")
    .replace(/[\u0000-\u001f\u007f​-‍﻿]/g, '')
    .replace(/\s+/g, ' ')
    .trim();
  if (!v) return { error: `No ${label.toLowerCase()}.` };
  if (v.length > 60) return { error: `${label} is longer than 60 characters.` };
  if (/@/.test(v)) return { error: `${label} "${v}" looks like an email address.` };
  if (/\d/.test(v)) return { error: `${label} "${v}" contains a number.` };
  if (/[&/+]|\band\b/i.test(v)) return { error: `${label} "${v}" looks like two people. Give each their own row.` };
  if (!NAME_RE.test(v)) return { error: `${label} "${v}" contains characters a name would not.` };
  let warning = null;
  const letters = v.replace(/[^\p{L}]/gu, '');
  if (letters.length > 1 && (letters === letters.toUpperCase() || letters === letters.toLowerCase())) {
    const fixed = titleCase(v);
    if (fixed !== v) {
      warning = `${label} "${v}" written as "${fixed}".`;
      v = fixed;
    }
  }
  return { value: v, warning };
}

/* ------------------------------------------------------ phone, EAA number */

/** Spreadsheets turn long numbers into 1.5187286717E10; undo that. */
function plainNumber(raw) {
  const s = String(raw ?? '').trim();
  if (/^\d+(\.\d+)?e\+?\d+$/i.test(s)) {
    const n = Number(s);
    if (Number.isSafeInteger(n)) return String(n);
  }
  return s.replace(/\.0+$/, '');
}

export function checkPhone(raw) {
  const s = plainNumber(raw);
  if (!s) return { value: null };
  const digits = s.replace(/\D/g, '');
  const international = s.startsWith('+') && !s.startsWith('+1');
  if (international && digits.length >= 8 && digits.length <= 15) return { value: s.slice(0, 32) };
  if (digits.length === 10 || (digits.length === 11 && digits[0] === '1')) {
    const formatted = formatPhone(digits);
    return { value: formatted };
  }
  return { value: null, warning: `Phone "${s}" was not recognised and is left blank.` };
}

export function checkEaa(raw) {
  const s = plainNumber(raw).replace(/^#/, '').trim();
  if (!s) return { value: null };
  if (/^\d{3,9}$/.test(s)) return { value: s };
  return { value: null, warning: `EAA number "${s}" was not recognised and is left blank.` };
}

/* ---------------------------------------------------------------- status */

/** Statuses that read as current members are ticked to start with. */
export const looksActive = (status) => {
  const s = String(status ?? '').toLowerCase();
  if (!s) return true;
  return /active|paid|current|member/.test(s) && !/not active|inactive|lapsed|former|expired/.test(s);
};

/* ---------------------------------------------------------------- the lot */

/**
 * `rows` are the sheet's rows (cell text). Returns { columns, rows, statuses }
 * where each row is checked against the others and against existing accounts.
 *
 * `include` is the set of Status values to import; rows with any other status
 * are marked `excluded` and take no part in the duplicate checks. Null means
 * the starting choice: the statuses that look like current members.
 */
export function checkRows(rows, { include = null } = {}) {
  const { headerRow, map, headings } = mapColumns(rows);
  const cell = (row, field) => (map[field] === undefined ? '' : String(row[map[field]] ?? ''));

  const existing = new Map(all('SELECT id, email, first_name, last_name FROM users').map((u) => [u.email.toLowerCase(), u]));
  const existingNames = new Map();
  for (const u of existing.values()) existingNames.set(`${u.first_name} ${u.last_name}`.toLowerCase(), u);
  const pendingRequests = new Set(all("SELECT email FROM membership_applications WHERE status = 'pending'").map((a) => a.email.toLowerCase()));

  const seenEmail = new Map();
  const seenName = new Map();
  const out = [];
  const statuses = new Map();

  rows.slice(headerRow + 1).forEach((row, i) => {
    const line = headerRow + i + 2; // as the spreadsheet numbers it
    const status = cell(row, 'status').trim();
    const raw = {
      status,
      first: cell(row, 'first'),
      last: cell(row, 'last'),
      email: cell(row, 'email'),
      phone: cell(row, 'phone'),
      eaa: cell(row, 'eaa'),
    };
    if (!Object.values(raw).some((v) => v.trim())) return;
    statuses.set(status, (statuses.get(status) ?? 0) + 1);
    const wanted = include ? include.has(status) : looksActive(status);
    if (!wanted) {
      out.push({ line, raw, status, ok: false, excluded: true, errors: [], warnings: [], clean: null });
      return;
    }

    const errors = [];
    const warnings = [];
    const first = checkName(raw.first, 'First name');
    const last = checkName(raw.last, 'Last name');
    const email = checkEmail(raw.email);
    const phone = checkPhone(raw.phone);
    const eaa = checkEaa(raw.eaa);
    for (const r of [first, last, email, phone, eaa]) {
      if (r.error) errors.push(r.error);
      if (r.warning) warnings.push(r.warning);
    }

    if (email.value) {
      const account = existing.get(email.value);
      if (account) errors.push(`Already has an account (${account.first_name} ${account.last_name}).`);
      else if (seenEmail.has(email.value)) errors.push(`Same email as row ${seenEmail.get(email.value)}.`);
      else seenEmail.set(email.value, line);
      if (!account && pendingRequests.has(email.value)) warnings.push('Has a membership request waiting; approve or decline it after the import.');
    }
    if (first.value && last.value) {
      const key = `${first.value} ${last.value}`.toLowerCase();
      const namesake = existingNames.get(key);
      if (namesake && namesake.email.toLowerCase() !== email.value) {
        warnings.push(`A member called ${namesake.first_name} ${namesake.last_name} already exists with a different email (${namesake.email}). Check this is not the same person.`);
      }
      if (seenName.has(key) && !errors.length) warnings.push(`Same name as row ${seenName.get(key)}, with a different email.`);
      else seenName.set(key, line);
    }

    out.push({
      line,
      raw,
      status,
      ok: errors.length === 0,
      errors,
      warnings,
      clean: errors.length
        ? null
        : { email: email.value, firstName: first.value, lastName: last.value, phone: phone.value, eaaNumber: eaa.value },
    });
  });

  return {
    columns: Object.fromEntries(Object.entries(map).map(([k, i]) => [k, headings[i]])),
    rows: out,
    statuses: [...statuses.entries()].map(([name, count]) => ({
      name,
      count,
      included: include ? include.has(name) : looksActive(name),
    })),
  };
}
