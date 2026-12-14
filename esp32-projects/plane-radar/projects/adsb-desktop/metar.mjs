/*
 * ESP32 Plane Radar · read a METAR yourself, on the desktop first (ticket 25).
 *
 * radar/main/metar.c, line for line: the same groups, the same rules, so
 * the board and this agree on every report (the lesson checks 14,224).
 * It makes the same report object as weather.mjs's readReport(), so
 * windText(), runways() and the rest work on it unchanged.
 *
 *   METAR K5B2 142229Z AUTO 00000KT 5SM OVC014 09/09 A2988
 *   station, day and time (UTC), automatic, wind, visibility, cloud,
 *   temperature/dew point, pressure. Reading stops at RMK (only the exact
 *   temperatures are taken from the remarks) or a trend (NOSIG, BECMG, TEMPO).
 *
 *   node metar.mjs "METAR EGBB 142220Z 22005KT 9999 FEW030 08/05 Q1019"
 *                                       decode one, group by group, then as the board shows it
 */
import { pathToFileURL } from 'node:url';

const isDigits = (s, n) => s.length >= n && /^\d+$/.test(s.slice(0, n));
const num = (s, n) => parseInt(s.slice(0, n), 10);

/* obs_time(): "142229Z" is day 14, 22:29 UTC, of this month ... or last month's. */
function daysInMonth(y, m) { return new Date(Date.UTC(y, m, 0)).getUTCDate(); }
function obsTime(day, hh, mm, now) {
  if (now < 1600000000) return 0;                       /* the clock isn't set: not known */
  const t = new Date(now * 1000);
  let y = t.getUTCFullYear(), m = t.getUTCMonth() + 1;
  for (let back = 0; back < 3; back++) {
    if (day <= daysInMonth(y, m)) {
      const x = Date.UTC(y, m - 1, day, hh, mm) / 1000;
      if (x <= now + 3600) return x;                    /* up to an hour ahead: clocks differ a little */
    }
    if (--m === 0) { m = 12; y--; }
  }
  return 0;
}

/* read_wind(): 22005KT, 22005G15KT, VRB03KT, 00000KT, 05003MPS ... */
function readWind(s, w) {
  let n = s.length, k = 1;
  if (n > 2 && s.endsWith('KT')) n -= 2;
  else if (n > 3 && s.endsWith('MPS')) { n -= 3; k = 1.943844; }
  else if (n > 3 && s.endsWith('KMH')) { n -= 3; k = 0.539957; }
  else return false;
  if (n === 5 && s.startsWith('/////')) return true;   /* there, but not measured */
  let dir;
  if (s.startsWith('VRB')) dir = -1;
  else if (isDigits(s, 3) && num(s, 3) <= 360) dir = num(s, 3) % 360;
  else return false;
  const body = s.slice(3, n), m = body.match(/^(\d+)(?:G(\d+))?$/);
  if (!m || m[1].length < 2 || m[1].length > 3 || (m[2] !== undefined && (m[2].length < 2 || m[2].length > 3))) return false;
  const spd = +m[1], gst = m[2] !== undefined ? +m[2] : 0;
  w.wdir = dir;
  w.wspd = cround(spd * k);
  w.wgst = gst > 0 ? cround(gst * k) : 0;
  if (w.wdir === 0 && dir !== -1 && num(s, 3) === 0) w.wdir = w.wspd === 0 ? -2 : -1;   /* 00000KT calm; 00023KT variable */
  return true;
}
const cround = x => Math.sign(x) * Math.round(Math.abs(x));   /* C's lround: halves away from zero */
const isWindRange = s => /^\d{3}V\d{3}$/.test(s);       /* "180V240": skipped */

/* Visibility: 9999, 4000, 0800NDV, 12KM, CAVOK; 10SM, P6SM, 1/2SM, M1/4SM, "1 1/2SM" */
function readFraction(s) {
  const m = s.match(/^(\d+)\/(\d+)$/);
  return m && +m[2] > 0 ? +m[1] / +m[2] : null;
}
function readVisMiles(s, before, w) {
  if (s.length < 3 || !s.endsWith('SM')) return false;
  let t = s.slice(0, -2), plus = false;
  if (t[0] === 'P' || t[0] === 'M') { plus = t[0] === 'P'; t = t.slice(1); }
  let v;
  if (t.includes('/')) {
    v = readFraction(t);
    if (v === null) return false;
    if (before && before.length <= 2 && /^\d+$/.test(before)) v += +before;   /* "1 1/2SM" */
  } else {
    if (!t.length || t.length > 3 || !/^\d+$/.test(t)) return false;
    v = +t;
  }
  w.visib_sm = Math.fround(v);
  w.visib_plus = plus || (t.length === 2 && v === 10);
  return true;
}
const DIRS = ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW', 'NDV'];
function readVisMetres(s, w) {
  let m;
  if ((s.length === 3 || s.length === 4) && /^\d+KM$/.test(s)) m = parseInt(s, 10) * 1000;
  else if (isDigits(s, 4) && (s.length === 4 || DIRS.includes(s.slice(4)))) m = num(s, 4);
  else return false;
  if (m === 9999) { w.visib_sm = 6; w.visib_plus = true; }
  else { w.visib_sm = Math.fround(Math.round(m / 1609.34 * 100) / 100); w.visib_plus = false; }
  return true;
}

/* Weather: -RA, +TSRA, VCSH, BR, FZFG ... */
const CODES = new Set('MI PR BC DR BL SH TS FZ DZ RA SN SG IC PL GR GS UP BR FG FU VA DU SA HZ PY PO SQ FC SS DS'.split(' '));
function isWeather(s) {
  if (s[0] === '-' || s[0] === '+') s = s.slice(1);
  if (s.startsWith('VC')) s = s.slice(2);
  if (!s.length || s.length % 2 || s.length > 8) return false;
  for (let i = 0; i < s.length; i += 2) if (!CODES.has(s.slice(i, i + 2))) return false;
  return true;
}

/* Cloud: FEW030, SCT045CB, OVC///, VV002, CLR, SKC, NSC, NCD */
const RANK = { FEW: 1, SCT: 2, BKN: 3, OVC: 4, OVX: 5 };
function addCloud(w, cover, base) {
  if (w.clouds.length >= 4) return;
  w.clouds.push({ cover, base });
  if ((RANK[cover] ?? 0) > (RANK[w.cover] ?? 0)) w.cover = cover;
}
function readCloud(s, w) {
  if (s === 'CLR' || s === 'NSC' || s === 'NCD') { if (!w.cover) w.cover = 'CLR'; return true; }
  if (s === 'SKC') { if (!w.cover) w.cover = 'SKC'; return true; }
  if (/^VV(\d{3}|\/\/\/)$/.test(s)) {
    if (isDigits(s.slice(2), 3)) { w.vertVis = num(s.slice(2), 3) * 100; addCloud(w, 'OVX', w.vertVis); }
    return true;
  }
  const c = s.slice(0, 3);
  if (s.length < 6 || !RANK[c] || c === 'OVX') return false;
  const h = s.slice(3, 6), rest = s.slice(6), known = /^\d{3}$/.test(h);
  if (!known && h !== '///') return false;
  if (rest && rest !== 'CB' && rest !== 'TCU' && rest !== '///') return false;
  if (known) addCloud(w, c, +h * 100);
  return true;
}

/* Temperature/dew point: 09/M02, M01/M03, 25/, 11///; and T02680247 in the remarks */
function tempPart(s) {
  const minus = s.length === 3 && s[0] === 'M';
  if (minus) s = s.slice(1);
  if (s.length !== 2 || !/^\d\d$/.test(s)) return null;
  return minus ? -(+s) : +s;
}
function readTemps(s, w) {
  const i = s.indexOf('/');
  if (i < 0) return false;
  const a = s.slice(0, i), b = s.slice(i + 1);
  if (a.length < 2 || a.length > 3 || b.length > 3) return false;
  if (b.includes('/') && !/^\/+$/.test(b)) return false;
  const t = tempPart(a);
  if (t === null) return false;
  w.temp = t;
  const d = b.length ? tempPart(b) : null;
  if (d !== null) w.dewp = d;
  return true;
}
const tenths = s => /^[01]\d{3}$/.test(s) ? Math.fround((s[0] === '1' ? -1 : 1) * num(s.slice(1), 3) / 10) : null;
function readRemarkTemps(s, w) {
  if (s[0] !== 'T' || (s.length !== 5 && s.length !== 9)) return;
  const t = tenths(s.slice(1, 5));
  if (t === null) return;
  w.temp = t;
  if (s.length === 9) { const d = tenths(s.slice(5, 9)); if (d !== null) w.dewp = d; }
}

/* Pressure: A2988 (the middle of 29.88-29.89, in hPa to a tenth, as aviationweather.gov), Q1019 */
function readPressure(s, w) {
  if (!/^[AQ]\d{4}$/.test(s)) return false;
  const v = num(s.slice(1), 4);
  const hpa = Math.fround(s[0] === 'Q' ? v : Math.round((v + 0.25) / 100 * 33.8639 * 10) / 10);
  if (hpa > 850 && hpa < 1100) w.qnh = hpa;
  return true;
}
const saysMiles = raw => /(?:[0-9/])SM(?: |$)/.test(raw);

/* metar_parse(): the report, or null if it isn't a METAR. If 'groups' is an
 * array, each word is added to it with what took it: [word, kind]
 * (only here, for the lesson and the command line: the C doesn't need it). */
export function parseMetar(raw, now, groups = null) {
  const g = (t, k) => { if (groups) groups.push([t, k]); };
  if (typeof raw !== 'string') return null;
  let text = raw.replace(/[^\x20-\x7e]/g, ' ').replace(/ +/g, ' ').trim().slice(0, 191).replace(/[ =]+$/, '');
  const w = { station: '', lat: 0, lon: 0, obs: 0, wdir: -2, wspd: -1, wgst: 0, visib_sm: -1, visib_plus: false, temp: null, dewp: null,
              qnh: 0, cat: '', weather: '', cover: '', clouds: [], vertVis: -1, us: saysMiles(text), raw: text, taf: '' };
  const tok = text.split(' ').filter(Boolean).slice(0, 40);
  let i = 0;
  if (tok[i] === 'METAR' || tok[i] === 'SPECI') g(tok[i++], 'type');
  if (!/^[A-Z0-9]{4}$/.test(tok[i] ?? '') || !/[A-Z]/.test(tok[i])) return null;
  w.station = tok[i];
  g(tok[i++], 'station');
  const tm = (tok[i] ?? '').match(/^(\d\d)(\d\d)(\d\d)Z$/);
  if (!tm) return null;
  const day = +tm[1], hh = +tm[2], mm = +tm[3];
  if (day < 1 || day > 31 || hh > 23 || mm > 59) return null;
  w.obs = obsTime(day, hh, mm, now);
  g(tok[i++], 'time');
  let wind = false, vis = false, temps = false, pressure = false, sky = false;
  for (; i < tok.length; i++) {
    const s = tok[i];
    if (s === 'RMK') {
      g(s, 'rmk');
      while (++i < tok.length) { const before = w.temp; readRemarkTemps(tok[i], w); g(tok[i], w.temp !== before || /^T[01]\d{3}([01]\d{3})?$/.test(tok[i]) ? 'tenths' : 'skip'); }
      break;
    }
    if (s === 'NOSIG' || s === 'BECMG' || s === 'TEMPO') { for (; i < tok.length; i++) g(tok[i], 'trend'); break; }
    if (s === 'NIL') return null;
    if (s === 'AUTO' || s === 'COR') { g(s, 'auto'); continue; }
    if (!wind && readWind(s, w)) { wind = true; g(s, 'wind'); continue; }
    if (isWindRange(s)) { g(s, 'range'); continue; }
    if (s === 'CAVOK') { w.visib_sm = 6; w.visib_plus = true; w.cover = 'CAVOK'; vis = sky = true; g(s, 'cavok'); continue; }
    if (!vis && !temps && (readVisMiles(s, i > 0 ? tok[i - 1] : null, w) || readVisMetres(s, w))) { vis = true; g(s, 'vis'); continue; }
    if (!vis && !temps && i + 1 < tok.length && s.length <= 2 && /^\d+$/.test(s)) { g(s, 'vispart'); continue; }
    if (s[0] === 'R' && /\d/.test(s[1] ?? '') && s.includes('/')) { g(s, 'rvr'); continue; }
    if (!temps && isWeather(s)) {
      const next = (w.weather ? w.weather + ' ' : '') + s;
      if (next.length < 24) w.weather = next;
      g(s, 'wx');
      continue;
    }
    if (!temps && readCloud(s, w)) { sky = true; g(s, 'cloud'); continue; }
    if (!temps && readTemps(s, w)) { temps = true; g(s, 'temp'); continue; }
    if (!pressure && readPressure(s, w)) { pressure = true; g(s, 'pressure'); continue; }
    g(s, 'skip');
  }
  w.cat = sky ? category(w) : '';
  return w;
}

/* metar_category(): VFR, MVFR, IFR, LIFR from the ceiling and visibility. */
export function category(w) {
  if (w.visib_sm < 0) return '';
  let ceiling = -1;
  for (const c of w.clouds) if ((RANK[c.cover] ?? 0) >= 3 && c.base >= 0 && (ceiling < 0 || c.base < ceiling)) ceiling = c.base;
  const v = w.visib_sm;
  if ((ceiling >= 0 && ceiling < 500) || v < 1) return 'LIFR';
  if ((ceiling >= 0 && ceiling < 1000) || v < 3) return 'IFR';
  if ((ceiling >= 0 && ceiling <= 3000) || v <= 5) return 'MVFR';
  return 'VFR';
}

/* For the lesson and the command line: what one group says, in words. */
const WX_WORDS = { MI: 'shallow', PR: 'partial', BC: 'patches of', DR: 'drifting', BL: 'blowing', SH: 'showers of', TS: 'thunderstorm', FZ: 'freezing',
  DZ: 'drizzle', RA: 'rain', SN: 'snow', SG: 'snow grains', IC: 'ice crystals', PL: 'ice pellets', GR: 'hail', GS: 'small hail', UP: 'precipitation (unknown kind)',
  BR: 'mist', FG: 'fog', FU: 'smoke', VA: 'volcanic ash', DU: 'dust', SA: 'sand', HZ: 'haze', PY: 'spray', PO: 'dust whirls', SQ: 'squalls', FC: 'funnel cloud',
  SS: 'sandstorm', DS: 'duststorm' };
const DESCRIBE = { MI: 'shallow', PR: 'partial', BC: 'patches of', DR: 'low drifting', BL: 'blowing', SH: 'showers of', TS: 'thunderstorm with', FZ: 'freezing' };
const WX_ALONE = { MI: 'shallow', PR: 'partial', BC: 'patches', DR: 'drifting', BL: 'blowing', SH: 'showers', TS: 'thunderstorm', FZ: 'freezing' };
const COVER_WORDS = { FEW: 'a few (1-2 eighths of the sky)', SCT: 'scattered (3-4 eighths)', BKN: 'broken (5-7 eighths)', OVC: 'overcast (8 eighths)' };
const thou = n => n.toLocaleString('en-GB');
export function describe(t, kind) {
  let m;
  switch (kind) {
    case 'type': return t === 'SPECI' ? 'a special report: the weather changed' : 'a routine report';
    case 'station': return `the station, ${t}`;
    case 'time': return `day ${+t.slice(0, 2)}, ${t.slice(2, 4)}:${t.slice(4, 6)} UTC (Z): the month and year are "now"`;
    case 'auto': return t === 'AUTO' ? 'automatic: no one looked out of the window' : 'a correction to an earlier report';
    case 'wind': {
      if (t.startsWith('/////')) return 'wind: there, but not measured';
      m = t.match(/^(\d{3}|VRB)(\d{2,3})(?:G(\d{2,3}))?(KT|MPS|KMH)$/);
      const u = { KT: 'kt', MPS: 'metres a second', KMH: 'km/h' }[m[4]], from = m[1] === 'VRB' ? 'variable' : m[1] === '000' ? (+m[2] ? 'variable' : '') : `from ${m[1]} degrees true`;
      if (+m[2] === 0) return 'wind: calm';
      return `wind ${from} at ${+m[2]} ${u}${m[3] ? `, gusting ${+m[3]}` : ''}`;
    }
    case 'range': return `the wind swings between ${t.slice(0, 3)} and ${t.slice(4)} degrees: skipped`;
    case 'cavok': return 'Ceiling And Visibility OK: 10 km or more, no cloud below 5,000 ft, no weather';
    case 'vis':
      if (t === '9999' || t.startsWith('9999')) return 'visibility 10 km or more';
      if (/KM$/.test(t)) return `visibility ${parseInt(t, 10)} km`;
      if (/^\d{4}/.test(t)) return `visibility ${thou(+t.slice(0, 4))} m${t.length > 4 ? ` (${t.slice(4) === 'NDV' ? 'no directional variation' : 'towards ' + t.slice(4)})` : ''}`;
      return `visibility ${t.startsWith('P') ? 'more than ' : t.startsWith('M') ? 'less than ' : ''}${t.replace(/^[PM]/, '').replace('SM', '')} statute miles${t.includes('/') ? ' (plus any whole miles just before it)' : ''}${t === '10SM' ? ' (it reports 10 at most: "10+")' : ''}`;
    case 'vispart': return 'the whole miles of the visibility that follows';
    case 'rvr': return 'runway visual range: skipped';
    case 'wx': {
      let s = t, pre = '';
      if (s[0] === '-') { pre = 'light '; s = s.slice(1); } else if (s[0] === '+') { pre = 'heavy '; s = s.slice(1); }
      let vc = '';
      if (s.startsWith('VC')) { vc = ' nearby'; s = s.slice(2); }
      const codes = s.match(/../g) ?? [], how = codes.filter(c => DESCRIBE[c]), what = codes.filter(c => !DESCRIBE[c]).map(c => WX_WORDS[c]);
      const lead = how.map(c => what.length ? DESCRIBE[c] : WX_ALONE[c]).join(' ');
      return 'weather: ' + pre + [lead, what.join(' and ')].filter(Boolean).join(' ') + vc;
    }
    case 'cloud':
      if (t === 'CLR' || t === 'SKC') return 'no cloud';
      if (t === 'NSC') return 'no significant cloud';
      if (t === 'NCD') return 'no cloud detected (automatic)';
      if (t.startsWith('VV')) return t === 'VV///' ? 'sky hidden, how far up unknown' : `sky hidden: vertical visibility ${thou(+t.slice(2) * 100)} ft (a ceiling)`;
      if (t.slice(3, 6) === '///') return `${COVER_WORDS[t.slice(0, 3)]}, height not measured: left out`;
      return `cloud ${COVER_WORDS[t.slice(0, 3)]} at ${thou(+t.slice(3, 6) * 100)} ft${['BKN', 'OVC'].includes(t.slice(0, 3)) ? ': a ceiling' : ''}${t.endsWith('CB') ? ', cumulonimbus' : t.endsWith('TCU') ? ', towering cumulus' : ''}`;
    case 'temp': {
      const [a, b] = t.split('/'), c = x => /^M?\d\d$/.test(x) ? (x[0] === 'M' ? -+x.slice(1) : +x) + '°C' : 'missing';
      return `temperature ${c(a)}, dew point ${c(b)} (M is minus)`;
    }
    case 'pressure': return t[0] === 'Q' ? `QNH ${+t.slice(1)} hPa` : `altimeter ${t.slice(1, 3)}.${t.slice(3)} inches of mercury`;
    case 'rmk': return 'remarks follow: only the exact temperatures are read';
    case 'tenths': return 'the temperature and dew point to a tenth of a degree';
    case 'trend': return 'a forecast for the next 2 hours: not read as now';
    default: return 'not needed here: skipped';
  }
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { windText, visText, cloudText, tempText, qnhText } = await import('./weather.mjs');
  const raw = process.argv.slice(2).join(' ');
  if (!raw) { console.error('Usage: node metar.mjs "METAR EGBB 142220Z 22005KT 9999 FEW030 08/05 Q1019"'); process.exit(1); }
  const groups = [], w = parseMetar(raw, Date.now() / 1000, groups);
  if (!w) { console.error('Not a METAR: it needs a station and a day/time like 142220Z'); process.exit(1); }
  for (const [t, k] of groups) console.log(`${t.padEnd(12)} ${describe(t, k)}`);
  console.log('');
  const z = w.obs ? new Date(w.obs * 1000).toISOString().slice(0, 16).replace('T', ' ') + 'Z' : 'not known';
  console.log(`Station  ${w.station}\nTime     ${z}\nWind     ${windText(w)}\nVis      ${visText(w)}${w.weather ? '  ' + w.weather : ''}\n` +
              `Cloud    ${cloudText(w)}\nTemp     ${tempText(w)}\nPressure ${qnhText(w)}\nCategory ${w.cat || '-'}`);
}
