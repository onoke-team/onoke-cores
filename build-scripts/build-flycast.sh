#!/bin/sh
# Builds upstream flyinghead/flycast (Dreamcast / Naomi / Atomiswave) as a dynamic
# aarch64 .so core for the Switch.
#
#   ./build-flycast.sh          build
#   ./build-flycast.sh clean    reconfigure from scratch
#
# Output: extern/flycast/flycast_libretro.so
# Copy to: sdmc:/switch/onoke/cores/
set -e

if [ ! -d /opt/devkitpro ]; then
    SELF="$(cd "$(dirname "$0")" && pwd)/$(basename "$0")"
    command -v cygpath > /dev/null 2>&1 && SELF="$(cygpath -w "$SELF")"
    exec "C:/devkitPro/msys2/usr/bin/bash.exe" -l "$SELF" "$@"
fi

export DEVKITPRO=/opt/devkitpro
export PATH="/usr/bin:$DEVKITPRO/tools/bin:$DEVKITPRO/devkitA64/bin:$PATH"

DIR="$(cd "$(dirname "$0")" && pwd)"
SRC="$DIR/extern/flycast"

[ -d "$SRC" ] || { echo "$SRC does not exist"; exit 1; }
cd "$SRC"

[ "$1" = "clean" ] && rm -rf build-nx

CMAKE_BIN=/usr/bin/cmake
[ -x "$CMAKE_BIN" ] || CMAKE_BIN=cmake

if [ ! -f build-nx/CMakeCache.txt ]; then
    "$CMAKE_BIN" -B build-nx -G "Unix Makefiles" \
        -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" \
        -DCMAKE_BUILD_TYPE=Release \
        -DLIBRETRO=ON -DUSE_VULKAN=OFF -DUSE_OPENMP=OFF -DUSE_HOST_LIBZIP=OFF \
        -DCMAKE_DEPENDS_USE_COMPILER=OFF
fi

JOBS="$(nproc 2>/dev/null || echo 8)"
make -C build-nx -j"$JOBS" combined
make -f switch-so.mk

echo
echo "OK -> $SRC/flycast_libretro.so"
echo "Copy to sdmc:/switch/onoke/cores/"
