#!/usr/bin/env bash
# One-command test run for a Linux / CoderFlow container.
#
# Starts a throwaway server (its own database under /tmp, port 3100, mail to the
# outbox only), runs scripts/smoke.mjs against it, stops it, and exits with the
# suite's result. Never touches the preview server on port 3000 or its data.
#
#   scripts/container-test.sh               domain root, container time zone
#   scripts/container-test.sh --utc         server in UTC, as Fly runs it
#   scripts/container-test.sh --prefix      under a BASE_PATH prefix
#   scripts/container-test.sh --test-mode   with test mode on (sample sign-ins)
#   scripts/container-test.sh --all         all of the above, one run each
#
# Log: /tmp/eaa-smoke.log (server: /tmp/eaa-test-server.log)
set -u
cd "$(dirname "$0")/.."

if [ "${1:-}" = "--all" ]; then
  rc=0
  for flags in "" "--utc --prefix" "--test-mode"; do
    echo "== container-test.sh $flags"
    "$0" $flags || rc=1
  done
  exit $rc
fi

UTC=""; PREFIX=""; TM=0
for a in "$@"; do
  case "$a" in
    --utc) UTC=UTC ;;
    --prefix) PREFIX=/tasks/container-test/app/3100 ;;
    --test-mode) TM=1 ;;
    *) echo "unknown option: $a"; exit 2 ;;
  esac
done

[ -d node_modules ] || npm ci --no-audit --no-fund >/dev/null

PORT=3100
export PORT BASE_URL=http://localhost:$PORT DATA_DIR=/tmp/eaa-container-test MAIL_TRANSPORT=outbox
export BASE_PATH="$PREFIX" TEST_MODE=$TM SCHEDULER=0
# Throwaway secrets, shared by the server and the suite (it signs unsubscribe links). Never printed.
SESSION_SECRET=$(node -e "console.log(require('crypto').randomBytes(32).toString('hex'))")
CSRF_SECRET=$(node -e "console.log(require('crypto').randomBytes(32).toString('hex'))")
export SESSION_SECRET CSRF_SECRET
# Email to info@: a throwaway webhook secret and a stand-in for Resend's API,
# which the suite itself serves on 3199. Notifications go to a test address.
RESEND_WEBHOOK_SECRET="whsec_$(node -e "console.log(require('crypto').randomBytes(24).toString('base64'))")"
export RESEND_WEBHOOK_SECRET RESEND_API_KEY=re_container_test RESEND_API_BASE=http://127.0.0.1:3199
export INBOUND_ADDRESSES=info@eaa1699.org CONTACT_EMAIL=chapter.inbox@example.com
# A held hostname (src/middleware/hold.js): the suite asks for it by Host header.
export HOLD_HOSTS=held.example.test HOLD_UNTIL=2099-01-01T00:00:00-05:00

if curl -s -o /dev/null "http://localhost:$PORT/"; then
  echo "Port $PORT is busy; stop whatever is on it first." >&2
  exit 2
fi

rm -rf "$DATA_DIR"
npm run seed >/tmp/eaa-container-seed.log 2>&1 || { echo "seed failed: /tmp/eaa-container-seed.log" >&2; exit 1; }
TZ=$UTC node server.js >/tmp/eaa-test-server.log 2>&1 &
SERVER=$!
trap 'kill $SERVER 2>/dev/null' EXIT
for _ in $(seq 1 30); do
  curl -s -o /dev/null "http://localhost:$PORT$PREFIX/healthz" && break
  sleep 0.5
done

node scripts/smoke.mjs >/tmp/eaa-smoke.log 2>&1
rc=$?
grep -E "^  FAIL|passed" /tmp/eaa-smoke.log
grep -E "SECURITY|Unhandled|\[unhandledRejection\]" /tmp/eaa-test-server.log | head -5
exit $rc
