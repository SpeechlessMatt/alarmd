# alarmd

**English** | [简体中文](README.zh-CN.md)

A wall-clock alarm daemon for Android containers: it wakes the device from
suspend and runs a task at a chosen wall-clock time.

## Why alarmd

Inside a container, `cron`, Go timers, Node `setTimeout` and `sleep` usually
use `CLOCK_MONOTONIC` or relative time. Once the device suspends:

- those clocks stop, and the task waits until the device wakes again;
- a job meant for 20:00 may run at 21:30;
- a container process cannot use Android's `AlarmManager`;
- systemd timer `WakeSystem=` is ignored in a container.

alarmd connects wall-clock deadlines to the kernel's wake capability: a client
registers a deadline, alarmd wakes the device from suspend, runs or notifies
the task, then releases the wake lock and lets the device suspend again.

Typical uses:

- cron-like scheduled scripts inside a container;
- long-delay Go / Node / DSH timers;
- polling, watchdogs and cleanup jobs that must run while the device sleeps;
- "wake at exactly A" rather than "notice A after the device happens to wake".

It is not a full cron implementation, a process supervisor, or an Android
user-space scheduler. Root and `CAP_WAKE_ALARM` are required.

## How it works

1. A client registers a wall-clock deadline over a local socket.
2. alarmd converts it to a boot-time deadline and arms a
   `timerfd(CLOCK_BOOTTIME_ALARM)`.
3. While suspended, that timer acts as a wakeup source and wakes the device at
   the deadline.
4. alarmd briefly holds `/sys/power/wake_lock`, then runs `exec` / `signal` /
   `notify` / `wake`.
5. It releases the wake lock, so the device can suspend again.
6. A separate `CLOCK_REALTIME` timer detects clock jumps and recomputes the
   deadline.

See [skills/alarmd/SKILL.md](skills/alarmd/SKILL.md) for the design, protocol
and edge cases.

## Status

**V1**:

- `at` / `every` / `daily` schedules; `exec` / `signal` / `notify` / `wake`
  actions;
- `timerfd(CLOCK_BOOTTIME_ALARM)` + `TFD_TIMER_ABSTIME` wakeups;
- `CLOCK_REALTIME` + `TFD_TIMER_CANCEL_ON_SET` for clock changes;
- `/sys/power/wake_lock` reference counting, stale-lock cleanup and release on
  job timeout;
- control socket `0600 root`, client socket `0660 root:<gid>`;
- non-root clients may only use `notify` / `wake`; `exec` / `signal` are
  root-only;
- persistence for `at` jobs, SIGHUP config reload and child timeout handling.

**V2**: 5-field cron, log rotation and static builds are still planned.

## Documentation

- [skills/alarmd/SKILL.md](skills/alarmd/SKILL.md) — architecture, protocol, deployment and debugging
- [references/design.md](skills/alarmd/references/design.md) — design baseline
- [references/verification.md](skills/alarmd/references/verification.md) — root, suspend and end-to-end checks
- [references/releasing.md](skills/alarmd/references/releasing.md) — local and CI releases
- [TODO.md](TODO.md) — roadmap and open-source checklist

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Install:

```sh
sudo cmake --install build
# Default prefix is /usr/local: binary /usr/local/bin/alarmd,
# config /usr/local/etc/alarmd.conf.
# Optional systemd unit:
cmake -S . -B build -DALARMD_INSTALL_SYSTEMD=ON
sudo cmake --install build
```

You can also use the GitHub Releases tarball
`alarmd-<version>-linux-<arch>.tar.gz`. It contains an install tree with
`bin/`, `etc/`, `lib/systemd/` and `share/doc/`, which is useful when the
target machine has no compiler toolchain.

## Release

A `v*` tag triggers [.github/workflows/release.yml](.github/workflows/release.yml):
it builds `x86_64` on `ubuntu-latest` and `aarch64` on `ubuntu-24.04-arm`,
runs the tests and attaches the tarballs to the GitHub Release.

Local build: `VERSION=0.1.2 ./tools/release.sh`.

See [skills/alarmd/references/releasing.md](skills/alarmd/references/releasing.md).

## Run

```sh
alarmd -f                       # foreground; use this under systemd/s6/runit
alarmd -f -c /etc/alarmd.conf
alarmd -f -s /run/alarmd.sock
alarmd -d                       # manual double-fork; not for systemd Type=simple
```

First root check:

```sh
sudo ./tools/root-verify.sh              # capabilities, wake_lock, 3s timerfd
sudo ./tools/root-verify.sh --suspend-test 10
sudo ./tools/root-smoke.sh               # start alarmd and run an at job
```

## Clients and ecosystem

`alarmd` does not depend on a particular application. Any process can use the
`notify` contract on `/run/alarmd/client.sock`, and root can use `exec` /
`signal` through the control socket.

- `alarmctl`: the bundled command-line client, suitable for scripts and manual
  operations;
- [`dsh-alarmd`](https://github.com/SpeechlessMatt/dsh-alarmd): an optional DSH
  client that maps DSH schedules to alarmd `notify` jobs. It is versioned and
  released separately.

DSH is just one consumer, not a core dependency of alarmd.

## Uninstall

The install also provides `alarmd-uninstall` (default
`/usr/local/sbin/alarmd-uninstall`):

```sh
# Show what would be removed
sudo alarmd-uninstall --dry-run

# Stop/disable the service and remove unit, binaries and /run sockets;
# keep config, state and logs
sudo alarmd-uninstall

# Also remove config, state and logs
sudo alarmd-uninstall --purge
```

To remove only files installed by `cmake --install` (without touching the
service or data):

```sh
cmake --build build --target uninstall
```

`--prefix /usr/local` selects the prefix. `--purge` removes
`/usr/local/etc/alarmd.conf`, `/etc/alarmd.conf`, `/var/lib/alarmd` and
`/var/log/alarmd`.

## Client

```sh
# exec/signal require root; the control socket is 0600
sudo alarmctl ping
sudo alarmctl at +5m exec "/usr/local/bin/job"
sudo alarmctl every 15m exec "/usr/local/bin/poll"
sudo alarmctl list
sudo alarmctl cancel <id>
```

`notify` requires a custom client that keeps its connection open; `alarmctl`
does not provide `notify`.

A normal user can inspect their own jobs:

```sh
alarmctl -s /run/alarmd/client.sock ping
alarmctl -s /run/alarmd/client.sock list
```

## Permissions

- Control socket: `/run/alarmd.sock`, `0600 root`, allows `exec` / `signal`.
- Client socket: `/run/alarmd/client.sock`, `0660 root:<client_gid>`; allows
  `notify` / `wake` / `LIST` / `CANCEL` for the caller's own jobs.
- Non-root clients can never register `exec` / `signal`, so a container client
  cannot use the root alarmd as a privilege-escalation path.

For example, a service running as uid 1000 in the container needs
`client_gid = 1000`.

## systemd

systemd is only the supervisor (`Type=simple` + `Restart=on-failure`). Do not
use a systemd timer with `WakeSystem=` for scheduling: in a container,
`systemd-detect-virt=container-other` and `WakeSystem=` is ignored.

## Scope and requirements

alarmd depends on the host kernel's alarmtimer and Android wake lock, so it
requires:

- a container sharing the Android host kernel (not a VM with its own kernel);
- root with `CAP_WAKE_ALARM` in `CapEff`;
- writable `/sys/power/wake_lock` (some devices also require
  `CAP_DAC_OVERRIDE`);
- `timerfd(CLOCK_BOOTTIME_ALARM)` not blocked by seccomp;
- no time-namespace offset.

It does not depend on a specific container runtime. droidspaces, chroot and
other shared-kernel Android containers can use it if the requirements above
hold. The current verification environment is droidspaces (Redmi 13C,
aarch64, custom kernel).

The README does not maintain a "recommended container" list: such lists age
quickly and alarmd should not choose a runtime for the user. Match the
requirements above.

## License

Apache License 2.0. See [LICENSE](LICENSE).

Copyright 2026 the alarmd contributors.
