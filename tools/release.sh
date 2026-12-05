#!/bin/sh
#
# Build, test and package alarmd for the current architecture.
# Env:
#   VERSION       release version (default: exact git tag or ALARMD_VERSION)
#   ARCH          artifact architecture (default: uname -m)
#   BUILD_DIR     build directory (default: build-release-$ARCH)
#   DIST          output directory (default: dist)
#   CMAKE_ARGS    extra cmake args (e.g. cross toolchain / static)
#
set -eu
cd "$(dirname "$0")/.."

if [ -z "${VERSION:-}" ]; then
    VERSION=$(git describe --tags --exact-match 2>/dev/null || true)
    VERSION=${VERSION#v}
fi
if [ -z "${VERSION:-}" ]; then
    VERSION=$(sed -n 's/^#define ALARMD_VERSION "\(.*\)"/\1/p' include/alarmd.h)
fi
[ -n "${VERSION:-}" ] || { echo "cannot determine VERSION" >&2; exit 1; }

ARCH=${ARCH:-$(uname -m)}
BUILD_DIR=${BUILD_DIR:-build-release-$ARCH}
DIST=${DIST:-dist}
CMAKE_ARGS=${CMAKE_ARGS:-}

rm -rf "$BUILD_DIR" "$DIST"

# shellcheck disable=SC2086
cmake -S . -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DALARMD_BUILD_TESTS=ON \
    -DALARMD_INSTALL_SYSTEMD=ON \
    $CMAKE_ARGS

cmake --build "$BUILD_DIR" -j
ctest --test-dir "$BUILD_DIR" --output-on-failure

NAME="alarmd-${VERSION}-linux-${ARCH}"
ROOT="$DIST/root-$ARCH"
mkdir -p "$ROOT"
DESTDIR="$PWD/$ROOT" cmake --install "$BUILD_DIR"
mkdir -p "$DIST/$NAME"
cp -a "$ROOT/usr/local/." "$DIST/$NAME/"
tar -C "$DIST" -czf "$DIST/${NAME}.tar.gz" "$NAME"
( cd "$DIST" && sha256sum "${NAME}.tar.gz" > "${NAME}.tar.gz.sha256" )
rm -rf "$ROOT" "$DIST/$NAME"

echo "package: $DIST/${NAME}.tar.gz"
echo "sha256:  $DIST/${NAME}.tar.gz.sha256"
