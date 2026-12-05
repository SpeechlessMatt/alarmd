#!/bin/sh
#
# root-verify.sh: verify the root-only prerequisites for alarmd.
#
# Usage:
#   sudo ./root-verify.sh
#       Safe checks: caps, /sys/power, wake_lock acquire/release,
#       CLOCK_BOOTTIME_ALARM timerfd (3s, no suspend).
#
#   sudo ./root-verify.sh --suspend-test [seconds]
#       Additionally suspend the whole device (default 10s) and rely on the
#       alarm timer to wake it.  WARNING: SSH may drop.  Run inside tmux/screen
#       or with nohup:
#         sudo nohup ./root-verify.sh --suspend-test 10 >/tmp/alarmd-verify.log 2>&1 &
#       then reconnect and cat /tmp/alarmd-verify.log
#
# The script must run as root.  It compiles probe_timerfd.c from the same
# directory into /tmp and removes it afterwards.

set -u

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROBE="$DIR/probe_timerfd.c"
BIN=/tmp/alarmd_probe_timerfd
LOCK=alarmd-root-verify

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (sudo $0)" >&2
    exit 1
fi

echo "==== identity ===="
id
echo "--- capabilities ---"
grep -E '^(CapInh|CapPrm|CapEff|CapBnd|NoNewPrivs)' /proc/self/status

echo
echo "==== systemd / container ===="
systemctl is-system-running 2>&1 || true
systemd-detect-virt 2>&1 || true
cat /run/systemd/container 2>/dev/null || true

echo
echo "==== /sys/power ===="
ls -l /sys/power/wake_lock /sys/power/wake_unlock 2>&1
cat /sys/power/state 2>&1
readlink /proc/self/ns/time 2>&1

echo
echo "==== wake_lock acquire/release ===="
if printf '%s' "$LOCK" > /sys/power/wake_lock 2>/tmp/alarmd-wl.err; then
    echo "acquire: OK"
    sleep 1
    echo "active: $(cat /sys/power/wake_lock 2>/dev/null || echo '(read failed)')"
    if printf '%s' "$LOCK" > /sys/power/wake_unlock 2>/tmp/alarmd-wl.err; then
        echo "release: OK"
    else
        echo "release: FAIL ($(cat /tmp/alarmd-wl.err))"
    fi
else
    echo "acquire: FAIL ($(cat /tmp/alarmd-wl.err))"
fi
rm -f /tmp/alarmd-wl.err

echo
echo "==== timerfd(CLOCK_BOOTTIME_ALARM), safe 3s ===="
if [ ! -f "$PROBE" ]; then
    echo "ERROR: $PROBE not found" >&2
    exit 1
fi
if ! cc -O2 -Wall -Wextra -std=c11 -o "$BIN" "$PROBE"; then
    echo "ERROR: compile failed" >&2
    exit 1
fi
"$BIN" --seconds 3
RC=$?

echo
if [ "${1:-}" = "--suspend-test" ]; then
    SECS=${2:-10}
    echo "==== SUSPEND TEST (${SECS}s) ===="
    echo "WARNING: the whole device will suspend now. SSH may drop."
    "$BIN" --suspend "$SECS"
    RC=$?
else
    echo "==== suspend test skipped ===="
    echo "run: sudo $0 --suspend-test 10"
fi

rm -f "$BIN"
exit "$RC"
