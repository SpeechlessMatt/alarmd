# TODO / roadmap

## Scheduling

- [ ] 5-field cron parser (`*`, `*/n`, lists, ranges) with DST tests.
- [ ] `alarmctl history` / last-fired ring buffer for observability.
- [ ] Per-uid rate limits and quotas on the client socket.
- [ ] Optional socket activation.

## Operations

- [ ] Log rotation / size cap.
- [ ] Verify `ALARMD_STATIC` with musl and a non-glibc container.
- [x] GitHub Actions release workflow (x86_64 + aarch64 cross).
- [ ] `clang-format` / `-Werror` CI gate.

## Testing

- [ ] Clock-change, DST and catch-up tests.
- [ ] Suspend/resume matrix on real hardware.
- [ ] Fuzz the line protocol parser.

## Open source

- [x] Apache-2.0 `LICENSE` added.
- [ ] Add a remote, CI, release notes and tags.
