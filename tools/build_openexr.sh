#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Build Imath + OpenEXR into out/deps/openexr so that CMake can pick them up
# automatically (CMakeLists prepends that prefix to CMAKE_PREFIX_PATH).
#
# Only needed when the system has no OpenEXR package. Prefer:
#   macOS:    brew install openexr
#   Windows:  vcpkg install openexr:x64-windows
#   Debian:   sudo apt install libopenexr-dev libimath-dev
#
# Usage: ./tools/build_openexr.sh
set -euo pipefail

cd "$(dirname "$0")/.."
ROOT="$(pwd)"
DEPS="$ROOT/out/deps"
SRC="$DEPS/src"
PREFIX="$DEPS/openexr"

IMATH_VERSION="3.1.11"
OPENEXR_VERSION="3.2.4"

mkdir -p "$SRC" "$PREFIX"
cd "$SRC"

if [[ ! -d "Imath-$IMATH_VERSION" ]]; then
    curl -sSL -o imath.tar.gz \
        "https://github.com/AcademySoftwareFoundation/Imath/archive/refs/tags/v$IMATH_VERSION.tar.gz"
    tar xzf imath.tar.gz
fi

if [[ ! -d "openexr-$OPENEXR_VERSION" ]]; then
    curl -sSL -o openexr.tar.gz \
        "https://github.com/AcademySoftwareFoundation/OpenEXR/archive/refs/tags/v$OPENEXR_VERSION.tar.gz"
    tar xzf openexr.tar.gz
fi

JOBS="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"

echo "== Imath $IMATH_VERSION =="
cmake -S "Imath-$IMATH_VERSION" -B "$DEPS/build/imath" -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=ON
cmake --build "$DEPS/build/imath" -j"$JOBS"
cmake --install "$DEPS/build/imath"

echo "== OpenEXR $OPENEXR_VERSION =="
cmake -S "openexr-$OPENEXR_VERSION" -B "$DEPS/build/openexr" -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_PREFIX_PATH="$PREFIX" -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=ON \
    -DOPENEXR_BUILD_TOOLS=OFF -DOPENEXR_BUILD_PYTHON=OFF \
    -DOPENEXR_INSTALL_EXAMPLES=OFF -DOPENEXR_INSTALL_DOCS=OFF
cmake --build "$DEPS/build/openexr" -j"$JOBS"
cmake --install "$DEPS/build/openexr"

echo
echo "installed -> $PREFIX"
echo "now reconfigure the project: cmake --preset macos-release   (EXR should report enabled)"
