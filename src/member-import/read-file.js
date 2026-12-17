import zlib from 'node:zlib';
import { parseDelimited } from '../lib/csv.js';

/**
 * Turns an uploaded spreadsheet into rows of cell text.
 *
 * Accepts CSV / TSV (what Google Sheets and Excel export) and .xlsx (what
 * "Download as Microsoft Excel" gives). The .xlsx reader is deliberately
 * small: it reads the first worksheet's cell values and nothing else
 * (no formulas, styles or macros are ever evaluated), so the site does not
 * take on a spreadsheet library for a one-off job.
 *
 * Throws ImportFileError with a sentence for the admin when it cannot.
 */

export class ImportFileError extends Error {}

const MAX_ROWS = 2000;
const MAX_UNZIPPED = 20 * 1024 * 1024;

export function readSpreadsheet(buffer, originalName = '') {
  if (!buffer?.length) throw new ImportFileError('That file is empty.');
  const head = buffer.subarray(0, 8);
  if (head[0] === 0x50 && head[1] === 0x4b && head[2] === 0x03 && head[3] === 0x04) return cap(readXlsx(buffer));
  if (head[0] === 0xd0 && head[1] === 0xcf && head[2] === 0x11 && head[3] === 0xe0) {
    throw new ImportFileError('That is an old-style .xls workbook. Save it as .xlsx or CSV and try again.');
  }
  let text = buffer.toString('utf8');
  if (text.includes('\u0000')) throw new ImportFileError('That does not look like a spreadsheet or CSV file.');
  if (text.charCodeAt(0) === 0xfeff) text = text.slice(1);
  const firstLine = text.split(/\r?\n/, 1)[0];
  const delimiter = /\.tsv$/i.test(originalName) || (firstLine.split('\t').length > firstLine.split(',').length) ? '\t' : ',';
  return cap(parseDelimited(text, delimiter));
}

/**
 * Blank rows are kept (as empty arrays) so row numbers match the spreadsheet's;
 * trailing blank rows are dropped.
 */
function cap(rows) {
  const blank = (r) => !r.some((c) => String(c ?? '').trim());
  const out = rows.map((r) => (blank(r) ? [] : r));
  while (out.length && !out[out.length - 1].length) out.pop();
  const used = out.filter((r) => r.length).length;
  if (used > MAX_ROWS) throw new ImportFileError(`That file has ${used} rows; the limit is ${MAX_ROWS}.`);
  return out;
}

// RFC 4180 CSV. parseDelimited lives in lib/csv.js (the fly-in list import uses it too).
export { parseDelimited };

/* --------------------------------------------------------------- .xlsx */

/** Reads the zip's central directory: name -> entry. */
function zipEntries(buf) {
  // End of central directory: the last 0x06054b50 within the final 64 KB.
  let eocd = -1;
  for (let i = buf.length - 22; i >= Math.max(0, buf.length - 65557); i--) {
    if (buf.readUInt32LE(i) === 0x06054b50) {
      eocd = i;
      break;
    }
  }
  if (eocd < 0) throw new ImportFileError('That .xlsx file is damaged or incomplete.');
  const count = buf.readUInt16LE(eocd + 10);
  let p = buf.readUInt32LE(eocd + 16);
  const entries = new Map();
  for (let n = 0; n < count; n++) {
    if (p + 46 > buf.length || buf.readUInt32LE(p) !== 0x02014b50) throw new ImportFileError('That .xlsx file is damaged.');
    const method = buf.readUInt16LE(p + 10);
    const compressed = buf.readUInt32LE(p + 20);
    const nameLen = buf.readUInt16LE(p + 28);
    const extraLen = buf.readUInt16LE(p + 30);
    const commentLen = buf.readUInt16LE(p + 32);
    const local = buf.readUInt32LE(p + 42);
    const name = buf.toString('utf8', p + 46, p + 46 + nameLen);
    entries.set(name, { method, compressed, local });
    p += 46 + nameLen + extraLen + commentLen;
  }
  return entries;
}

function readEntry(buf, entries, name) {
  const e = entries.get(name);
  if (!e) return null;
  if (e.local + 30 > buf.length || buf.readUInt32LE(e.local) !== 0x04034b50) throw new ImportFileError('That .xlsx file is damaged.');
  const start = e.local + 30 + buf.readUInt16LE(e.local + 26) + buf.readUInt16LE(e.local + 28);
  const data = buf.subarray(start, start + e.compressed);
  try {
    if (e.method === 0) return data.toString('utf8');
    if (e.method === 8) return zlib.inflateRawSync(data, { maxOutputLength: MAX_UNZIPPED }).toString('utf8');
  } catch {
    throw new ImportFileError('That .xlsx file is too large or damaged to read.');
  }
  throw new ImportFileError('That .xlsx file uses a compression this page cannot read. Save it as CSV instead.');
}

const decode = (s) =>
  s.replace(/&(#x[0-9a-f]+|#\d+|amp|lt|gt|quot|apos);/gi, (m, code) => {
    const c = code.toLowerCase();
    if (c === 'amp') return '&';
    if (c === 'lt') return '<';
    if (c === 'gt') return '>';
    if (c === 'quot') return '"';
    if (c === 'apos') return "'";
    const n = c.startsWith('#x') ? parseInt(c.slice(2), 16) : parseInt(c.slice(1), 10);
    return Number.isFinite(n) && n > 0 && n < 0x110000 ? String.fromCodePoint(n) : '';
  });

/** All the <t> text in a fragment (a shared string can be split into rich-text runs). */
const textOf = (xml) => [...xml.matchAll(/<t(?:\s[^>]*)?>([\s\S]*?)<\/t>/g)].map((m) => decode(m[1])).join('');

/** "BC12" -> 54 (zero-based column index). */
function columnIndex(ref) {
  const letters = /^([A-Z]+)/.exec(ref)?.[1] ?? 'A';
  let n = 0;
  for (const ch of letters) n = n * 26 + (ch.charCodeAt(0) - 64);
  return n - 1;
}

function readXlsx(buf) {
  const entries = zipEntries(buf);
  if (entries.has('xl/vbaProject.bin')) throw new ImportFileError('That workbook contains macros. Save it as a plain .xlsx or CSV.');

  // The first sheet in the workbook's own order, which is not always sheet1.xml.
  let sheetPath = 'xl/worksheets/sheet1.xml';
  const workbook = readEntry(buf, entries, 'xl/workbook.xml');
  const rels = readEntry(buf, entries, 'xl/_rels/workbook.xml.rels');
  const firstSheet = workbook && /<sheet\b[^>]*\br:id="([^"]+)"/.exec(workbook)?.[1];
  if (firstSheet && rels) {
    const rel = [...rels.matchAll(/<Relationship\b[^>]*>/g)].map((m) => m[0]).find((r) => r.includes(`Id="${firstSheet}"`));
    const target = rel && /Target="([^"]+)"/.exec(rel)?.[1];
    if (target) sheetPath = target.startsWith('/') ? target.slice(1) : `xl/${target.replace(/^\.\//, '')}`;
  }
  const sheet = readEntry(buf, entries, sheetPath);
  if (!sheet) throw new ImportFileError('Could not find a worksheet in that file.');

  const sharedXml = readEntry(buf, entries, 'xl/sharedStrings.xml') ?? '';
  const shared = [...sharedXml.matchAll(/<si>([\s\S]*?)<\/si>/g)].map((m) => textOf(m[1]));

  const rows = [];
  for (const rm of sheet.matchAll(/<row\b([^>]*?)(?:\/>|>([\s\S]*?)<\/row>)/g)) {
    const rowNum = Number(/\br="(\d+)"/.exec(rm[1])?.[1] ?? rows.length + 1);
    const cells = [];
    for (const cm of (rm[2] ?? '').matchAll(/<c\b([^>]*?)(?:\/>|>([\s\S]*?)<\/c>)/g)) {
      const attrs = cm[1];
      const inner = cm[2] ?? '';
      const ref = /\br="([A-Z]+\d+)"/.exec(attrs)?.[1];
      const col = ref ? columnIndex(ref) : cells.length;
      const type = /\bt="([^"]+)"/.exec(attrs)?.[1];
      const v = /<v>([\s\S]*?)<\/v>/.exec(inner)?.[1];
      let value = '';
      if (type === 's') value = shared[Number(v)] ?? '';
      else if (type === 'inlineStr') value = textOf(inner);
      else if (v != null) value = decode(v);
      cells[col] = value;
    }
    rows[rowNum - 1] = Array.from(cells, (c) => c ?? '');
    if (rows.length > MAX_ROWS * 2) break;
  }
  return Array.from(rows, (r) => r ?? []);
}
