# Releasing alarmd

Tags of the form `vX.Y.Z` trigger `.github/workflows/release.yml` on GitHub.

The workflow builds:

- `x86_64` natively on `ubuntu-latest`;
- `aarch64` with the `aarch64-linux-gnu` cross toolchain, static link, and
  tests run under `qemu-aarch64-static`.

Artifacts (`alarmd-<version>-linux-<arch>.tar.gz` and `.sha256`) are attached to
the GitHub Release.

## Local release

```sh
VERSION=0.1.1 ./tools/release.sh
```

`tools/release.sh` runs CMake, ctest, `cmake --install` into a staging root, and
packages `bin/`, `etc/`, `lib/systemd/` and `share/doc`.

## Cross release

```sh
sudo apt-get install -y gcc-aarch64-linux-gnu libc6-dev-arm64-cross qemu-user-static
VERSION=0.1.1 ARCH=aarch64 \
  CMAKE_ARGS='-DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake -DCMAKE_CROSSCOMPILING_EMULATOR=/usr/bin/qemu-aarch64-static;-L;/usr/aarch64-linux-gnu -DALARMD_STATIC=ON' \
  ./tools/release.sh
```
