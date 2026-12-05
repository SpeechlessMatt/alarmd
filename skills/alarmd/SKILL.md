---
name: alarmd
description: Use when working on alarmd, the C wall-clock alarm and wake-lock service for Android containers: scheduling, local socket protocol, systemd deployment, debugging, or client integrations.
---

# alarmd

alarmd is a root C daemon for Android containers. It schedules wall-clock jobs,
wakes the device with `timerfd(CLOCK_BOOTTIME_ALARM)`, holds
`/sys/power/wake_lock`, and exposes a pathname Unix socket.

DSH integration is a separate project (`dsh-alarmd`); do not add DSH code here.

## Read next

| Task | File |
|---|---|
| Architecture, time model, protocol, scheduling, security | `references/design.md` |
| Root checks, suspend test, daemonize check, environment findings | `references/verification.md` |
| Local and GitHub Actions releases | `references/releasing.md` |
| Roadmap and open-source checklist | `../../TODO.md` |

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## Invariants

- Deadlines are wall-clock; the wake timer is `CLOCK_BOOTTIME_ALARM` with
  `TFD_TIMER_ABSTIME`.
- Never write `/sys/class/rtc/rtc0/wakealarm`; timerfd lets Android's
  alarmtimer manage the RTC.
- `exec`/`signal` are allowed only on the control socket (`0600 root`).
  The client socket allows `notify`/`wake` only.
- `/sys/power/wake_lock` can be `0660` owned by a non-root uid; root needs
  `CAP_DAC_OVERRIDE`.
- Do not use `-d` under systemd `Type=simple`; use `-f`.
