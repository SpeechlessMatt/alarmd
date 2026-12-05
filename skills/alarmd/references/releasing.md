# Releasing alarmd

Tags of the form `vX.Y.Z` trigger `.github/workflows/release.yml` on GitHub.

The workflow builds:

- `x86_64` natively on `ubuntu-latest`;
- `aarch64` natively on `ubuntu-24.04-arm` (GitHub-hosted arm64 runner for
  public repositories).

Artifacts (`alarmd-<version>-linux-<arch>.tar.gz` and `.sha256`) are attached to
the GitHub Release.

## Local release

```sh
VERSION=0.1.1 ./tools/release.sh
```

`tools/release.sh` runs CMake, ctest, `cmake --install` into a staging root, and
packages `bin/`, `etc/`, `lib/systemd/` and `share/doc`.
