import config from './src/config.js';
import { createApp } from './src/app.js';
import { startMailWorker, stopMailWorker, closeMailTransport, outboxHealth } from './src/lib/mailer.js';
import { startStats, stopStats } from './src/lib/stats.js';
import { startScheduler, stopScheduler } from './src/lib/scheduler.js';
import { startBackupReporter, stopBackupReporter, describeReplica, storageProblem } from './src/lib/backup-report.js';
import { ensureTestAccounts, disableTestAccounts, TEST_PASSWORD } from './src/lib/test-mode.js';

const app = createApp();

// Test mode: sample accounts for every role, before the first request. When it
// is off, any test accounts left from an earlier run lose their password.
if (config.testMode) {
  await ensureTestAccounts();
} else {
  const disabled = disableTestAccounts();
  if (disabled) console.log(`  Test mode off: ${disabled} test account password${disabled === 1 ? '' : 's'} cleared.`);
}

const server = app.listen(config.port, config.host, () => {
  console.log(`\n  EAA Chapter 1699 — ${config.env}`);
  console.log(`  http://localhost:${config.port}\n`);

  // Started here rather than in createApp() so importing the app for a test or
  // a script never quietly starts sending real email.
  if (startMailWorker()) {
    const { pending, abandoned } = outboxHealth();
    console.log(
      `  Mail: SMTP via ${config.mail.smtp.host}:${config.mail.smtp.port}` +
        `, worker every ${config.mail.pollSeconds}s (${pending} queued, ${abandoned} given up on)\n`
    );
  } else {
    console.log('  Mail: queued to the database only — nothing is delivered (MAIL_TRANSPORT=outbox).\n');
  }

  console.log(`  Data: ${config.dataDir}`);
  const storage = storageProblem();
  if (storage) {
    console.error(`\n  !!! WARNING: ${storage}\n`);
  }

  if (config.backup.replicaUrl) {
    console.log(`  Backup: Litestream to ${describeReplica(config.backup.replicaUrl)}`);
  } else {
    console.log('  Backup: NONE. The database is not being backed up (see DEPLOY.md).');
  }
  if (startStats()) {
    console.log('  Visit stats: counting page views (no cookies, nothing personal stored)');
  }
  if (startScheduler()) {
    console.log('  Scheduler: sending meeting reminders (administrators can pause it from the Automation tab)');
  } else {
    console.log('  Scheduler: off (development; SCHEDULER=1 turns it on)');
  }
  if (startBackupReporter()) {
    console.log(`  Backup report: emailed daily after ${config.backup.reportHour}:00 Eastern\n`);
  } else {
    console.log(`  Backup report: off (${config.isProd ? 'BACKUP_REPORT=0' : 'development; BACKUP_REPORT=1 turns it on'})\n`);
  }

  if (config.testMode) {
    console.log('  TEST MODE: sample sign-ins are listed on /login (password ' + TEST_PASSWORD + '). Never for the live site.\n');
  }
  if (config.isDev) {
    console.log('  Seed the demo content with:  npm run seed');
    console.log('  Queued email (invites, resets) prints to this console.\n');
  }
});

// Give in-flight requests a chance to finish before the process exits, so a
// deploy never truncates someone's upload.
function shutdown(signal) {
  console.log(`\n[${signal}] shutting down…`);
  stopMailWorker();
  stopBackupReporter();
  stopScheduler();
  stopStats();
  server.close(async () => {
    // Closing the pool sends QUIT instead of dropping the connection, which
    // some relays count against you.
    await closeMailTransport().catch(() => {});
    process.exit(0);
  });
  setTimeout(() => process.exit(1), 10_000).unref();
}

process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('SIGINT', () => shutdown('SIGINT'));

process.on('unhandledRejection', (reason) => {
  console.error('[unhandledRejection]', reason);
});
