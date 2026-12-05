#!/bin/sh
#
# root-smoke.sh: run alarmd as root and verify the alarm-capable path.
# Requires CAP_WAKE_ALARM and a writable /sys/power/wake_lock.
#
#   sudo ./root-smoke.sh
#
set -u

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (sudo $0)" >&2
    exit 1
fi

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ALARMD=${ALARMD:-"$DIR/../build/alarmd"}

if [ ! -x "$ALARMD" ]; then
    echo "ERROR: $ALARMD not found; build the project first" >&2
    exit 1
fi

BASE=$(mktemp -d /tmp/alarmd-root-smoke.XXXXXX)
PID=

cleanup() {
    if [ -n "$PID" ]; then
        kill -TERM "$PID" 2>/dev/null || true
        wait "$PID" 2>/dev/null || true
    fi
}
trap cleanup EXIT

cat > "$BASE/alarmd.conf" <<EOF
hold_ms = 1000
max_hold_ms = 5000
client_max_hold_ms = 1000
catchup = once
grace_ms = 3600000
tz = Asia/Shanghai
max_jobs = 32
max_children = 4
job_timeout_ms = 5000
at +2s exec echo ROOT_SMOKE_OK >> $BASE/out.txt
EOF

echo "logs: $BASE"
"$ALARMD" -f -c "$BASE/alarmd.conf" \
    -s "$BASE/alarmd.sock" \
    --client-socket "$BASE/client.sock" \
    --state "$BASE/state" \
    --pidfile "$BASE/alarmd.pid" \
    --log "$BASE/alarmd.log" \
    --jobs-log "$BASE/jobs.log" &
PID=$!

sleep 3.5

if grep -q "ROOT_SMOKE_OK" "$BASE/out.txt" 2>/dev/null; then
    echo "PASS: job ran"
else
    echo "FAIL: job did not run"
fi

if grep -q "alarm capable: 1" "$BASE/alarmd.log" 2>/dev/null; then
    echo "PASS: CLOCK_BOOTTIME_ALARM is available"
else
    echo "FAIL: alarm capable != 1"
fi

grep -E "alarm capable|wake lock|spawn|exit=" "$BASE/alarmd.log" 2>/dev/null || true

kill -TERM "$PID"
wait "$PID" 2>/dev/null || true
PID=

echo "logs kept in $BASE"
