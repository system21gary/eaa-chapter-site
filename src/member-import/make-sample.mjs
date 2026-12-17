/**
 * Writes sample-members.xlsx: a made-up member list shaped like the chapter's
 * Google Sheet, with every kind of mistake the import page should catch.
 *
 *   node src/member-import/make-sample.mjs
 *
 * Every person is fictional (aviation pioneers' names, changed) and every
 * address is at an RFC 2606 domain (example.com/.org/.net), so even with
 * "send invitations" ticked nothing reaches a real inbox: the mailer never
 * attempts those domains. Two rows use the gmial.com / hotmial.com typos on
 * purpose; they fail the checks and are never written or mailed.
 *
 * ONE-OFF: goes with the rest of src/member-import/.
 */
import fs from 'node:fs';
import zlib from 'node:zlib';

const ACTIVE = 'Active - Dues Paid';
const PENDING = 'Active Dues Pending';
const INTERESTED = 'Interested but not Active';

// [status, first, last, email, phone, eaa, what the import should say]
const ROWS = [
  [ACTIVE, 'Amelia', 'Hartwell', 'amelia.hartwell@example.com', '(518) 555-0101', 1234567, 'Imports'],
  [PENDING, 'CHARLES', 'LINDQVIST', 'chuck.lindqvist@example.com', '518-555-0102', 7654321, 'Imports; name tidied to Charles Lindqvist'],
  [ACTIVE, 'bessie', 'coleman', 'Bessie.Coleman@Example.org', '+15185550103', 555123, 'Imports; name tidied, email lower-cased, phone (518) 555-0103'],
  [INTERESTED, 'Glenn', 'Curtiss', 'g.curtiss@example.net', '(518) 555-0104', '', 'Not included until you tick its status'],
  [ACTIVE, 'Wilbur', 'Wrightson', '', '(518) 555-0105', '', 'Skipped: no email'],
  [ACTIVE, 'Orville', 'Wrightson', 'orville.wrightson@gmial.com', '', '', 'Skipped: gmial.com typo'],
  [ACTIVE, 'Amelia', 'Hartwell', 'AMELIA.HARTWELL@example.com', '', '', 'Skipped: same email as row 2'],
  [ACTIVE, 'Jacqueline & Floyd', 'Cochrane', 'jfcochrane@example.com', '', '', 'Skipped: two people in one row'],
  [ACTIVE, 'Howard', 'Hughes2', 'howard.hughes@example.com', '', '', 'Skipped: number in a name'],
  [ACTIVE, 'Sally', 'Rideout', 'sally.rideout@example', '', '', 'Skipped: not a valid email'],
  [ACTIVE, 'Pancho', 'Barnes', 'pancho@example.com; pancho.barnes@example.org', '', '', 'Skipped: two emails in one cell'],
  [ACTIVE, 'Marta', 'Reyes', 'marta.reyes@example.org', '', '', 'Skipped: already has an account (seed demo member)'],
  [ACTIVE, 'Mia', 'Member', 'test.member@example.com', '', '', 'Skipped in test mode: the test member account'],
  [ACTIVE, 'Bob', 'Hoover', 'bob.hoover@example.com', '(518) 555-0113', 445566, 'Imports'],
  [PENDING, 'Bob', 'Hoover', 'r.a.hoover@example.net', '', '', 'Imports, with a note: same name as row 15'],
  [ACTIVE, 'Elinor', 'Smith', 'elinor.smith@example.com', '12345', 'ABC', 'Imports; phone and EAA # left blank with a note'],
  null, // a blank row: row numbers after it still match the sheet
  [ACTIVE, 'Neil', "O'Malley-Armstrong", 'neil.oma@example.com', '802 555 0199', '#998877', 'Imports; apostrophe and hyphen are fine, # dropped'],
  ['', 'Katherine', 'Stinson', 'kstinson@example.com', '', '', 'Imports: (no status) starts ticked'],
  ['Lapsed', 'Douglas', 'Corrigan', 'wrongway@example.com', '', '', 'Not included until you tick Lapsed'],
  [ACTIVE, 'Beryl', 'Markham', 'beryl markham@example.com', '', '', 'Skipped: space in the email'],
  [ACTIVE, 'Juan', 'Trippe', 'juan.trippe@hotmial.com', '', '', 'Skipped: hotmial.com typo'],
  [ACTIVE, 'Geraldine', 'Mock', 'jerrie.mock@example.com', 15185550120, 220011, 'Imports; phone stored by the sheet as a number'],
  [ACTIVE, 'Cal', '', 'cal.rodgers@example.com', '', '', 'Skipped: no last name'],
];

const HEAD = ['Status', 'First Name', 'Last Name', 'E-mail 1 - Value', 'Phone 1 - Value', 'EAA #', 'Expected result (not read by the import)'];

/* ------------------------------------------------------------- the sheet */

const strings = [];
const sIndex = (v) => {
  let i = strings.indexOf(v);
  if (i < 0) i = strings.push(v) - 1;
  return i;
};
const esc = (v) => String(v).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
const colName = (i) => String.fromCharCode(65 + i);
// Styles: 1 header (bold, grey), 2 green status, 3 amber status, 4 slate status, 5 note (italic grey)
const statusStyle = (v) => (v === ACTIVE ? 2 : v === PENDING ? 3 : v ? 4 : 0);

function cell(ref, value, style = 0) {
  const s = style ? ` s="${style}"` : '';
  if (value === '' || value == null) return style ? `<c r="${ref}"${s}/>` : '';
  if (typeof value === 'number') return `<c r="${ref}"${s}><v>${value}</v></c>`;
  return `<c r="${ref}"${s} t="s"><v>${sIndex(value)}</v></c>`;
}

const rowsXml = [];
rowsXml.push(`<row r="1">${HEAD.map((h, i) => cell(`${colName(i)}1`, h, 1)).join('')}</row>`);
ROWS.forEach((r, i) => {
  const n = i + 2;
  if (!r) return;
  rowsXml.push(
    `<row r="${n}">${r.map((v, c) => cell(`${colName(c)}${n}`, v, c === 0 ? statusStyle(v) : c === 6 ? 5 : 0)).join('')}</row>`
  );
});

const sheet = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">
<sheetViews><sheetView workbookViewId="0"><pane ySplit="1" topLeftCell="A2" activePane="bottomLeft" state="frozen"/></sheetView></sheetViews>
<cols><col min="1" max="1" width="26" customWidth="1"/><col min="2" max="3" width="20" customWidth="1"/><col min="4" max="4" width="44" customWidth="1"/><col min="5" max="5" width="18" customWidth="1"/><col min="6" max="6" width="11" customWidth="1"/><col min="7" max="7" width="58" customWidth="1"/></cols>
<sheetData>${rowsXml.join('')}</sheetData>
</worksheet>`;

const shared = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<sst xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" count="${strings.length}" uniqueCount="${strings.length}">${strings.map((s) => `<si><t xml:space="preserve">${esc(s)}</t></si>`).join('')}</sst>`;

const styles = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<styleSheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">
<fonts count="3"><font><sz val="11"/><name val="Calibri"/></font><font><b/><sz val="11"/><name val="Calibri"/></font><font><i/><sz val="10"/><color rgb="FF666666"/><name val="Calibri"/></font></fonts>
<fills count="6"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill>
<fill><patternFill patternType="solid"><fgColor rgb="FFDDDDDD"/></patternFill></fill>
<fill><patternFill patternType="solid"><fgColor rgb="FF7FE3B3"/></patternFill></fill>
<fill><patternFill patternType="solid"><fgColor rgb="FFB8860B"/></patternFill></fill>
<fill><patternFill patternType="solid"><fgColor rgb="FF2F4F5F"/></patternFill></fill></fills>
<borders count="1"><border/></borders>
<cellStyleXfs count="1"><xf/></cellStyleXfs>
<cellXfs count="6"><xf/>
<xf fontId="1" fillId="2" applyFont="1" applyFill="1"/>
<xf fillId="3" applyFill="1"/>
<xf fillId="4" applyFill="1"/>
<xf fillId="5" applyFill="1"/>
<xf fontId="2" applyFont="1"/></cellXfs>
</styleSheet>`;

const files = {
  '[Content_Types].xml': `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
<Default Extension="xml" ContentType="application/xml"/>
<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>
<Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>
<Override PartName="/xl/sharedStrings.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml"/>
<Override PartName="/xl/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml"/>
</Types>`,
  '_rels/.rels': `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/></Relationships>`,
  'xl/workbook.xml': `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="contacts (sample)" sheetId="1" r:id="rId1"/></sheets></workbook>`,
  'xl/_rels/workbook.xml.rels': `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/>
<Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/sharedStrings" Target="sharedStrings.xml"/>
<Relationship Id="rId3" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/>
</Relationships>`,
  'xl/worksheets/sheet1.xml': sheet,
  'xl/sharedStrings.xml': shared,
  'xl/styles.xml': styles,
};

/* --------------------------------------------------------------- the zip */

function zip(entries) {
  const locals = [];
  const centrals = [];
  let offset = 0;
  for (const [name, text] of Object.entries(entries)) {
    const raw = Buffer.from(text, 'utf8');
    const data = zlib.deflateRawSync(raw);
    const nameBuf = Buffer.from(name);
    const crc = zlib.crc32(raw);
    const local = Buffer.alloc(30);
    local.writeUInt32LE(0x04034b50, 0); local.writeUInt16LE(20, 4); local.writeUInt16LE(8, 8);
    local.writeUInt32LE(crc, 14); local.writeUInt32LE(data.length, 18); local.writeUInt32LE(raw.length, 22);
    local.writeUInt16LE(nameBuf.length, 26);
    const central = Buffer.alloc(46);
    central.writeUInt32LE(0x02014b50, 0); central.writeUInt16LE(20, 4); central.writeUInt16LE(20, 6); central.writeUInt16LE(8, 10);
    central.writeUInt32LE(crc, 16); central.writeUInt32LE(data.length, 20); central.writeUInt32LE(raw.length, 24);
    central.writeUInt16LE(nameBuf.length, 28); central.writeUInt32LE(offset, 42);
    locals.push(local, nameBuf, data);
    centrals.push(central, nameBuf);
    offset += local.length + nameBuf.length + data.length;
  }
  const cd = Buffer.concat(centrals);
  const end = Buffer.alloc(22);
  const n = Object.keys(entries).length;
  end.writeUInt32LE(0x06054b50, 0); end.writeUInt16LE(n, 8); end.writeUInt16LE(n, 10);
  end.writeUInt32LE(cd.length, 12); end.writeUInt32LE(offset, 16);
  return Buffer.concat([...locals, cd, end]);
}

const out = new URL('./sample-members.xlsx', import.meta.url);
fs.writeFileSync(out, zip(files));
console.log(`Wrote ${out.pathname} (${ROWS.filter(Boolean).length} people)`);
