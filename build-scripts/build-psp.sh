#!/bin/sh
# Builds PPSSPP (PSP) as a .so core for the Switch.
#
#   ./build-psp.sh          build
#   ./build-psp.sh clean    reconfigure from scratch
#
# Output: extern/ppsspp/ppsspp_libretro.so
# Copy to: sdmc:/switch/onoke/cores/
#
# PPSSPP is the only core that does NOT build with "make platform=libnx": its upstream
# libretro/Makefile only knows emscripten, ios-arm64, osx, qnx, tvos-arm64, unix and win.
# The Switch port exists (66 uses of PPSSPP_PLATFORM(SWITCH), plus
# Common/MemArenaHorizon.cpp and MemoryUtilHorizon.cpp) but it is out of date and only
# reachable through CMake.
#
# Works from ANY Windows bash: when not inside devkitPro's MSYS2, the script re-execs
# itself there.
set -e

if [ ! -d /opt/devkitpro ]; then
    SELF="$(cd "$(dirname "$0")" && pwd)/$(basename "$0")"
    command -v cygpath > /dev/null 2>&1 && SELF="$(cygpath -w "$SELF")"
    exec "C:/devkitPro/msys2/usr/bin/bash.exe" -l "$SELF" "$@"
fi

export DEVKITPRO=/opt/devkitpro
# /usr/bin goes FIRST on purpose, see the cmake comment below.
export PATH="/usr/bin:$DEVKITPRO/tools/bin:$DEVKITPRO/devkitA64/bin:$PATH"

DIR="$(cd "$(dirname "$0")" && pwd)"
SRC="$DIR/extern/ppsspp"

[ -d "$SRC" ] || { echo "$SRC does not exist"; exit 1; }
cd "$SRC"

# --- Submodules ----------------------------------------------------------------
# A clone with --recurse-submodules --shallow-submodules leaves several REGISTERED but
# with an empty worktree, and git considers them up to date: --force is needed.
# ffmpeg is skipped on purpose: its pinned commit is unreachable in a shallow clone and we
# do not need it (USE_FFMPEG=OFF). Without the "update none" the whole run aborts.
if [ ! -f ext/glslang/CMakeLists.txt ] || [ ! -d ext/armips/Archs ]; then
    echo ">> Initialising submodules (once, and it takes a while)..."
    git config submodule.ffmpeg.update none
    git submodule update --init --force --recursive
fi

[ "$1" = "clean" ] && rm -rf build-nx

CMAKE_BIN=/usr/bin/cmake
[ -x "$CMAKE_BIN" ] || CMAKE_BIN=cmake

if [ ! -f build-nx/CMakeCache.txt ]; then
    # MSYS's CMAKE, not mingw64's. dkp-initialize-path.cmake aborts with "CMake must be
    # installed and launched from msys2" when CMAKE_HOST_WIN32, and the one first on the
    # default PATH (/mingw64/bin/cmake) is exactly that one.
    #
    # -G "Unix Makefiles": otherwise it picks Ninja, which is not on the MSYS PATH.
    # -DUSE_FFMPEG=OFF: no ffmpeg submodule (see above). PSP loses some games' software
    #   video; the rest works.
    # -DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON: glslang's cmake_pch.hxx carries a POSIX path
    #   (/home/...) inside, which devkitA64, being a native .exe, cannot open.
    # -DCMAKE_DEPENDS_USE_COMPILER=OFF: same reason as in build-switch.sh -- gcc writes
    #   drive-letter paths into the .d files and MSYS's make reads the colon as a
    #   separator ("multiple target patterns"). The symptom misleads: the first build
    #   passes and the second fails.
    "$CMAKE_BIN" -B build-nx -G "Unix Makefiles" \
        -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DUSE_LIBNX=ON -DLIBRETRO=ON \
        -DUSE_FFMPEG=OFF -DUSE_DISCORD=OFF -DUSE_MINIUPNPC=OFF \
        -DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON \
        -DCMAKE_DEPENDS_USE_COMPILER=OFF
fi

JOBS="$(nproc 2>/dev/null || echo 8)"
make -C build-nx -j"$JOBS" ppsspp_libretro

# devkitA64 downgrades the SHARED target to a .a; the relink to a .so is separate.
make -f switch-so.mk

echo
echo "OK -> $SRC/ppsspp_libretro.so"
echo "Copy to sdmc:/switch/onoke/cores/"
