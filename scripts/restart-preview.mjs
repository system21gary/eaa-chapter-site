/**
 * Restarts the CoderFlow preview server so it picks up code changes.
 *
 *   node scripts/restart-preview.mjs
 *
 * In a CoderFlow task the container starts the site once, with `npm start`
 * (no file watching), on port 3000 under BASE_PATH=/tasks/<task>/app/3000, with
 * its database in ./data. Nothing restarts it, and the agent's own shell does
 * not have that process's settings (BASE_URL, CODER_TASK_ID...). This finds the
 * running `node server.js`, takes its environment as it is (read here, never
 * printed), stops it, and starts a detached replacement with the same
 * environment. Output goes to /tmp/eaa-preview.log.
 *
 * Linux only (reads /proc).
 */
import fs from 'node:fs';
import { execFileSync, spawn } from 'node:child_process';

const PORT = process.argv[2] || '3000';

function envOf(pid) {
  const raw = fs.readFileSync(`/proc/${pid}/environ`, 'utf8');
  return Object.fromEntries(raw.split('\0').filter(Boolean).map((kv) => {
    const i = kv.indexOf('=');
    return [kv.slice(0, i), kv.slice(i + 1)];
  }));
}

let pids = [];
try {
  pids = execFileSync('pgrep', ['-f', '(^|/)node server\.js$'], { encoding: 'utf8' }).split('\n').filter(Boolean).map(Number);
} catch { /* none running */ }
const target = pids.map((pid) => ({ pid, env: envOf(pid) })).find((p) => (p.env.PORT || '3000') === PORT);
if (!target) {
  console.error(`No "node server.js" on port ${PORT} to restart. Start the preview from the CoderFlow task page instead.`);
  process.exit(1);
}
const cwd = fs.readlinkSync(`/proc/${target.pid}/cwd`);
const { env } = target;

process.kill(target.pid, 'SIGTERM');
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
for (let i = 0; i < 40; i++) {
  try { process.kill(target.pid, 0); await wait(250); } catch { break; }
}

const log = fs.openSync('/tmp/eaa-preview.log', 'a');
const child = spawn(process.execPath, ['server.js'], { cwd, env, detached: true, stdio: ['ignore', log, log] });
child.unref();

const url = `http://localhost:${PORT}${env.BASE_PATH || ''}/healthz`;
for (let i = 0; i < 40; i++) {
  await wait(500);
  try {
    const res = await fetch(url);
    if (res.ok) {
      console.log(`Preview restarted (pid ${child.pid}) on port ${PORT}${env.BASE_PATH ? ` under ${env.BASE_PATH}` : ''}. Log: /tmp/eaa-preview.log`);
      process.exit(0);
    }
  } catch { /* not up yet */ }
}
console.error('The preview did not come back within 20 seconds. See /tmp/eaa-preview.log.');
process.exit(1);
