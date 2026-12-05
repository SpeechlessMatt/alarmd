# Verification log

## 2026-12-05 — root checks on `server13c`

Environment: Ubuntu 24.04.5, kernel 5.15.123-android13, systemd 255 as PID 1,
`systemd-detect-virt=container-other`, no time namespace.

### Capability / wake lock / timerfd

- `CapEff = 000001fffffeffff` (contains `CAP_WAKE_ALARM`).
- `/sys/power/wake_lock` acquire/release: OK (`alarmd-root-verify`).
- `timerfd_create(CLOCK_BOOTTIME_ALARM)`: OK.
- 3 s timer: fired with `expirations=1`; wall/boot/mono deltas ≈ 3001/3001/3001 ms.

### Forced suspend test

- Armed `CLOCK_BOOTTIME_ALARM` for +10 s, wrote `mem` to `/sys/power/state`.
- `write()` returned after resume; timer fired (`expirations=1`).
- Deltas: wall `10001 ms`, boot `10001 ms`, mono `7613 ms`.

Interpretation: the device did suspend (mono < boot) and the alarm timer fired,
but approximately 7.6 s of the 10 s window was awake. SSH/ADB or another wakeup
source may have resumed the device early, so this run proves the timerfd path,
not necessarily that the alarm alone woke the device from a full 10 s suspend.
A stricter test is to disconnect SSH, lock the screen, use a longer alarm, and
check that the mono delta is close to zero.

### Pending

- `tools/root-smoke.sh` (runs `alarmd` itself as root) has not been executed yet.

## 2026-12-05 — root smoke passed

`tools/root-smoke.sh` (runs `alarmd` itself as root, `at +2s exec ...`):

- `PASS: job ran`
- `PASS: CLOCK_BOOTTIME_ALARM is available` (`alarm capable: 1`)

V1 is accepted for the container environment.

## 2026-12-05 — `-d` daemonize path (local, non-root)

`root-smoke.sh` uses `-f` on purpose: systemd's `Type=simple` expects the process
to stay in the foreground. The `-d` path was checked separately on the dev host:

- pidfile contained the child pid (8), `PPID=1`, new session (`SID=7`);
- `alarmctl ping` returned `PONG`;
- `SIGTERM` shut it down cleanly.

`-d` is for manual use only; never put it in a `Type=simple` systemd unit.

## 2026-12-05 — DSH plugin

DSH plugin verification lives in the separate `dsh-alarmd` project.

## 2026-12-05 — frequent container clock adjustments

The container clock is adjusted frequently (`System clock synchronized: no`,
no RTC). `timerfd(CLOCK_REALTIME, TFD_TIMER_CANCEL_ON_SET)` therefore reports
`ECANCELED` often; alarmd re-arms and recomputes deadlines. The per-change log
is DEBUG to avoid filling the log.
