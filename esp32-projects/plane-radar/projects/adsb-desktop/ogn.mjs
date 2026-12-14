#!/usr/bin/env node
/*
 * ESP32 Plane Radar · OGN prototype (tickets 16 and 17, GJA-1023 and GJA-1024).
 *
 * The Open Glider Network: ground receivers pick up FLARM (gliders, tugs),
 * OGN trackers, PilotAware and more, and publish them as APRS text lines on
 * a plain TCP connection. This connects, logs in read-only, asks for one
 * area, prints what arrives, and sums up which receivers and aircraft were
 * heard. The parser here is the prototype for the board's C parser (ticket 17).
 *
 *   node ogn.mjs EGBB                 live, 80 km around Birmingham, until Ctrl+C
 *   node ogn.mjs 5B2 --minutes 10     Saratoga County: 10 minutes, then a summary
 *   node ogn.mjs EGBB --save          also save every line in captures/ (Git ignores it)
 *   node ogn.mjs --file fixtures/ogn-sample.txt      read a saved capture, no network
 *   node ogn.mjs --anonymise captures/x.txt out.txt  replace aircraft addresses (to share)
 *   node ogn.mjs --at -36.55,146.00 --km 150     anywhere else (latitude,longitude)
 *   node ogn.mjs EGBB --minutes 10 --ddb             ticket 17: also ask the Devices Database
 *                                                    who each one is, and apply the privacy rules
 *
 * Rules (OGN wiki): aprs.glidernet.org port 14580; always use a range filter
 * (r/lat/lon/km: KILOMETRES); the server sends "#" keep-alives about every
 * 20 s; send our own "#" line every few minutes; if nothing arrives for a
 * minute, reconnect. Respect opt-outs: never show aircraft whose owners said
 * "don't track" in the OGN Devices Database (ticket 17 checks that).
 */
import { pathToFileURL } from 'node:url';
import net from 'node:net';
import { createReadStream, mkdirSync, readFileSync, writeFileSync, appendFileSync } from 'node:fs';

const SERVER = 'aprs.glidernet.org', PORT = 14580;
const LOGIN = 'RADAR' + String(Math.floor(1000 + Math.random() * 9000));   /* read-only: any name, pass -1 */
const SITES = { EGBB: [52.454, -1.748], '5B2': [43.051, -73.861], KALB: [42.748, -73.802] };

/* ---------- the parser (the prototype for ticket 17) ---------- */
const TYPES = ['unknown', 'glider', 'tow plane', 'helicopter', 'skydiver', 'drop plane', 'hang glider', 'paraglider',
               'powered', 'jet', 'unknown', 'balloon', 'airship', 'drone', 'reserved', 'static obstacle'];
const ADDR = ['random', 'ICAO', 'FLARM', 'OGN'];

/* ddmm.mm + one more digit from !Wab! -> degrees */
const deg = (d, m, extra, hemi, neg) => (Number(d) + (Number(m) + extra / 1000) / 60) * (hemi === neg ? -1 : 1);

export function parseLine(line) {
  if (line.startsWith('#')) return { kind: 'server', text: line };
  const head = line.match(/^([^>]+)>([^,:]+)((?:,[^,:]+)*):(.*)$/);
  if (!head) return { kind: 'other', text: line };
  const [, from, tocall, pathText, body] = head;
  const path = pathText.split(',').filter(Boolean);
  const qAt = path.findIndex(p => /^qA/.test(p));
  const via = qAt >= 0 ? path[qAt + 1] : '';
  const isReceiver = path.includes('TCPIP*');                  /* receivers talk to the server directly */
  const pos = body.match(/^[\/@](\d{6})h(\d{2})(\d{2}\.\d{2})([NS])(.)(\d{3})(\d{2}\.\d{2})([EW])(.)(?:(\d{3})\/(\d{3}))?\/A=(-?\d{6})(.*)$/);
  if (isReceiver) {
    if (pos) return { kind: 'receiver', name: from, lat: deg(pos[2], pos[3], 0, pos[4], 'S'), lon: deg(pos[6], pos[7], 0, pos[8], 'W'), alt_ft: Number(pos[12]) };
    const st = body.match(/^>(\d{6})h (.*)$/);
    return { kind: 'receiver-status', name: from, text: st ? st[2] : body };
  }
  if (!pos) return { kind: 'other', text: line };
  const rest = pos[13];
  const w = rest.match(/!W(\d)(\d)!/) ?? [0, 0, 0];
  const a = {
    kind: 'aircraft', from, tocall, receiver: via, time: pos[1],
    lat: deg(pos[2], pos[3], +w[1], pos[4], 'S'), lon: deg(pos[6], pos[7], +w[2], pos[8], 'W'),
    track: pos[10] ? Number(pos[10]) : null, speed_kt: pos[11] ? Number(pos[11]) : null, alt_ft: Number(pos[12]),
  };
  let m;
  if ((m = rest.match(/ id([0-9A-F]{4})([0-9A-F]{6})\b/))) {          /* Naviter: 16 flag bits */
    const f = parseInt(m[1], 16);
    Object.assign(a, { stealth: !!(f & 0x8000), notrack: !!(f & 0x4000), type: (f >> 10) & 0xF, addrType: Math.min((f >> 4) & 0x3F, 3), address: m[2] });
  } else if ((m = rest.match(/ id([0-9A-F]{2})([0-9A-F]{6})\b/))) {   /* standard: STttttaa */
    const f = parseInt(m[1], 16);
    Object.assign(a, { stealth: !!(f & 0x80), notrack: !!(f & 0x40), type: (f >> 2) & 0xF, addrType: f & 3, address: m[2] });
  }
  if ((m = rest.match(/ ([+-]\d+)fpm/))) a.climb_fpm = Number(m[1]);
  if ((m = rest.match(/ ([+-][\d.]+)rot/))) a.turn_rot = Number(m[1]);
  if ((m = rest.match(/ ([\d.]+)dB/))) a.snr_db = Number(m[1]);
  if ((m = rest.match(/ A\d:(\S+)/))) a.callsign = m[1];               /* OGADSB: the ADS-B callsign */
  if ((m = rest.match(/ Sq(\d{4})/))) a.squawk = m[1];
  if ((m = rest.match(/ FL(\d+\.\d+)/))) a.fl = Number(m[1]);
  return a;
}

/* ---------- privacy and naming: the same rules as ogn_present() in ogn_parse.c ---------- */
const TYPE_WORD = t => ({ 1: 'Glider', 2: 'Tug', 3: 'Heli', 8: 'Powered', 9: 'Jet' })[t] ?? 'Aircraft';
/* id: undefined = the DDB hasn't answered; null = not registered; else its entry. */
export function present(b, id) {
  if (b.notrack || b.stealth) return null;                         /* never shown */
  if (b.tocall === 'OGADSB') return { label: b.callsign || b.address, named: true };   /* public ADS-B */
  if (id === undefined) return null;                               /* not until the DDB has answered */
  if (id && id.tracked !== 'Y') return null;                       /* "don't track me" */
  if (id && id.identified === 'Y') return { label: id.cn || id.registration || b.address, named: true };
  return { label: TYPE_WORD(b.type), named: false };               /* shown, not named */
}

/* Ask the DDB about these addresses, 10 at a time, one request every 2 s. */
export async function askDDB(addresses) {
  const out = new Map();
  for (let i = 0; i < addresses.length; i += 10) {
    const batch = addresses.slice(i, i + 10);
    const res = await fetch('https://ddb.glidernet.org/download/?j=1&device_id=' + batch.join(','), { headers: { 'User-Agent': 'esp32-plane-radar-prototype/1.0' } });
    const j = await res.json();
    for (const a of batch) out.set(a, j.devices.find(d => d.device_id === a) ?? null);   /* missing = not registered */
    if (i + 10 < addresses.length) await new Promise(r => setTimeout(r, 2000));
  }
  return out;
}

/* ---------- summary ---------- */
function summary(lines, ddb) {
  const rx = new Map(), ac = new Map(); let server = 0, other = 0;
  for (const l of lines) {
    const p = parseLine(l);
    if (p.kind === 'server') server++;
    else if (p.kind === 'receiver') rx.set(p.name, { ...(rx.get(p.name) ?? { heard: 0 }), lat: p.lat, lon: p.lon, alt_ft: p.alt_ft });
    else if (p.kind === 'receiver-status') { const v = p.text.match(/v[\d.]+\S*/); rx.set(p.name, { ...(rx.get(p.name) ?? { heard: 0 }), version: v?.[0], acfts: p.text.match(/(\d+\/\d+)Acfts\[1h\]/)?.[1] }); }
    else if (p.kind === 'aircraft') {
      const r = rx.get(p.receiver) ?? { heard: 0 }; r.heard++; rx.set(p.receiver, r);
      const k = p.address ?? p.from, e = ac.get(k) ?? { n: 0, receivers: new Set() };
      Object.assign(e, { n: e.n + 1, tocall: p.tocall, type: p.type, addrType: p.addrType, alt: p.alt_ft, climb: p.climb_fpm, callsign: p.callsign, last: p });
      e.receivers.add(p.receiver); ac.set(k, e);
    } else other++;
  }
  console.log(`\n${lines.length} lines: ${server} server keep-alives/comments, ${[...ac.values()].reduce((s, e) => s + e.n, 0)} aircraft beacons, ${other} other`);
  console.log(`\nRECEIVERS (${rx.size})`);
  for (const [n, r] of [...rx].sort()) console.log(`  ${n.padEnd(10)} ${r.lat != null ? `${r.lat.toFixed(3)}, ${r.lon.toFixed(3)}, ${r.alt_ft} ft` : '(no position beacon)'.padEnd(28)}  ${(r.version ?? '').padEnd(12)} aircraft heard here: ${r.heard}${r.acfts ? `  (its own count, last hour: ${r.acfts})` : ''}`);
  console.log(`\nAIRCRAFT (${ac.size})`);
  for (const [k, e] of [...ac].sort((a, b) => b[1].n - a[1].n)) {
    let shows = '';
    if (ddb) { const p = present(e.last, ddb.get(k)); shows = p ? `shows "${p.label}"${p.named ? '' : ' (unnamed)'}` : 'NOT SHOWN'; }
    console.log(`  ${k.padEnd(7)} ${String(e.tocall).padEnd(7)} ${(TYPES[e.type] ?? '?').padEnd(11)} ${(ADDR[e.addrType] ?? '?').padEnd(6)} ${String(e.alt).padStart(6)} ft  ${(e.callsign ?? '').padEnd(9)} ${String(e.n).padStart(4)} beacons via ${[...e.receivers].join(', ')}  ${shows}`);
  }
}

/* ---------- anonymise: same fake address for the same aircraft ---------- */
function anonymise(text) {
  const map = new Map(); let next = 0x100;
  const fake = real => { if (!map.has(real)) map.set(real, 'F0' + (next++).toString(16).toUpperCase().padStart(4, '0')); return map.get(real); };
  return text.split('\n').map(line => {
    const p = parseLine(line.replace(/^\d+\.\d+ /, ''));
    if (p.kind !== 'aircraft' || !p.address) return line;
    const f = fake(p.address);
    let out = line.split(p.address).join(f);                                   /* in the name and the id field */
    out = out.replace(/ A(\d):(\S+)/, (all, n, cs) => /^[A-Z]{3}\d[A-Z0-9]{0,4}$/.test(cs) ? all : ` A${n}:ANON${f.slice(-3)}`);   /* keep airline callsigns only */
    return out;
  }).join('\n');
}

/* ---------- live ---------- */
function live(site, km, minutes, save, withDDB) {
  const [lat, lon] = SITES[site] ?? site.split(',').map(Number);
  const filter = `r/${lat}/${lon}/${km}`;
  const lines = [], file = save ? `captures/ogn-${site}-${new Date().toISOString().replace(/[:.]/g, '-')}.txt` : null;
  if (file) mkdirSync('captures', { recursive: true });
  let sock, lastHeard = Date.now(), wait = 5;
  const stopAt = minutes ? Date.now() + minutes * 60000 : Infinity;
  const connect = () => {
    console.log(`Connecting to ${SERVER}:${PORT} as ${LOGIN}, filter ${filter} (${km} km around ${site})`);
    sock = net.connect(PORT, SERVER);
    let buf = '';
    sock.setEncoding('utf8');
    sock.on('connect', () => { sock.write(`user ${LOGIN} pass -1 vers esp32-plane-radar-prototype 0.1 filter ${filter}\r\n`); wait = 5; });
    sock.on('data', d => {
      lastHeard = Date.now(); buf += d;
      const parts = buf.split('\n'); buf = parts.pop();
      for (const raw of parts) { const l = raw.replace(/\r$/, ''); lines.push(l); console.log(l); if (file) appendFileSync(file, `${(Date.now() / 1000).toFixed(1)} ${l}\n`); }
    });
    sock.on('error', e => console.log(`# error: ${e.message}`));
    sock.on('close', () => { if (Date.now() < stopAt) { console.log(`# closed: reconnecting in ${wait} s`); setTimeout(connect, wait * 1000); wait = Math.min(wait * 2, 60); } });
  };
  connect();
  const tick = setInterval(() => {
    if (Date.now() >= stopAt) { clearInterval(tick); sock.destroy(); finish(lines, file, withDDB); }
    if (Date.now() - lastHeard > 60000) { console.log('# nothing for a minute: reconnecting'); lastHeard = Date.now(); sock.destroy(); }
  }, 1000);
  setInterval(() => sock.writable && sock.write('# esp32-plane-radar-prototype keepalive\r\n'), 240000);   /* ours, every 4 minutes */
  process.on('SIGINT', () => finish(lines, file, withDDB));
}

async function finish(lines, file, withDDB) {
  let ddb = null;
  if (withDDB) {
    const addrs = [...new Set(lines.map(parseLine).filter(p => p.kind === 'aircraft' && p.address && p.tocall !== 'OGADSB').map(p => p.address))];
    console.log(`\nAsking the OGN Devices Database about ${addrs.length} addresses (only ones heard)...`);
    try { ddb = await askDDB(addrs); } catch (e) { console.log('DDB lookup failed: ' + e.message + ' (so nothing would be shown)'); ddb = new Map(); }
  }
  summary(lines, ddb);
  if (file) console.log(`\nSaved: ${file}`);
  process.exit(0);
}

function main() {
  const a = process.argv.slice(2);
  const opt = k => { const i = a.indexOf(k); return i >= 0 ? a[i + 1] : null; };
  if (a.includes('--anonymise')) { const [inF, outF] = [opt('--anonymise'), a[a.indexOf('--anonymise') + 2]]; writeFileSync(outF, anonymise(readFileSync(inF, 'utf8'))); console.log(`Written ${outF}`); return; }
  if (opt('--file')) { summary(readFileSync(opt('--file'), 'utf8').split('\n').filter(Boolean).map(l => l.replace(/^\d+\.\d+ /, ''))); return; }
  const site = opt('--at') ?? (a.find(x => !x.startsWith('--') && isNaN(x) && x !== opt('--minutes') && x !== opt('--km')) ?? 'EGBB').toUpperCase();
  live(site, Number(opt('--km') ?? 80), Number(opt('--minutes') ?? 0), a.includes('--save'), a.includes('--ddb'));
}
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) main();   /* only when run, not when imported */
