#!/bin/sh
# Builds mGBA (Game Boy Advance, and also GB/GBC) as a .so core for the Switch.
#
#   ./build-gba.sh          build
#   ./build-gba.sh clean    reconfigure from scratch
#
# Output: extern/mgba/mgba_libretro.so
# Copy to: sdmc:/switch/onoke/cores/
#
# mGBA is, with PPSSPP, the second core that does NOT build with "make platform=libnx":
# the libretro fork has no libretro Makefile at all -- the core is a CMake target
# (BUILD_LIBRETRO=ON) of the same tree as the Qt and SDL frontends. Hence this script
# instead of a line in cores.lock.json's recipe.
#
# WHY IT IS WORTH THE EXTRA ROAD: GBA runs on vba_next today, an old fork of VBA-M tuned
# for speed. mGBA beats it on accuracy, compatibility, RTC, the solar sensor and
# savestates, and on top of that it plays GB and GBC. It is the core with the most games
# behind it in this library.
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
if [ "$1" = "clean" ]; then
    CLEAN=1
    SRC_REL="${2:-extern/mgba}"
    NAME="${3:-mgba}"
else
    CLEAN=0
    SRC_REL="${1:-extern/mgba}"
    NAME="${2:-mgba}"
fi
SRC="$DIR/$SRC_REL"

[ -d "$SRC" ] || { echo "$SRC does not exist"; exit 1; }
cd "$SRC"

[ "$CLEAN" = "1" ] && rm -rf build-nx

if [ ! -f build-nx/CMakeCache.txt ]; then
    # MSYS's CMAKE, not mingw64's: dkp-initialize-path.cmake aborts with "CMake must be
    # installed and launched from msys2" when CMAKE_HOST_WIN32, and the first one on the
    # default PATH (/mingw64/bin/cmake) is exactly that one.
    #
    # -G "Unix Makefiles": otherwise it picks Ninja, which is not on the MSYS PATH.
    # -DSKIP_LIBRARY=ON: only the libretro core; the shared libmgba is of no use here.
    # -DBUILD_QT/SDL=OFF: frontends we do not want (and could not build).
    # -DUSE_MINIZIP=ON: zipped ROMs. RomM serves plenty of them, and without this the core
    #   cannot open one.
    # -DUSE_FFMPEG / DISCORD / SQLITE3 / ELF / EPOXY / LIBZIP=OFF: none exist for the
    #   console, and the core does not need them.
    # -DCMAKE_DEPENDS_USE_COMPILER=OFF: as in build-switch.sh -- gcc writes drive-letter
    #   paths into the .d files and MSYS's make reads the colon as a separator ("multiple
    #   target patterns"). The symptom misleads: the first build passes and the second
    #   fails.
    /usr/bin/cmake -B build-nx -G "Unix Makefiles" \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_LIBRETRO=ON -DSKIP_LIBRARY=ON \
        -DBUILD_QT=OFF -DBUILD_SDL=OFF \
        -DUSE_MINIZIP=ON -DUSE_ZLIB=ON -DUSE_PNG=ON \
        -DUSE_LIBZIP=OFF -DUSE_FFMPEG=OFF -DUSE_DISCORD_RPC=OFF \
        -DUSE_SQLITE3=OFF -DUSE_ELF=OFF -DUSE_EPOXY=OFF \
        -DUSE_LUA=OFF -DUSE_JSON_C=OFF -DUSE_FREETYPE=OFF \
        -DCMAKE_DEPENDS_USE_COMPILER=OFF
fi

make -C build-nx -j8 mgba_libretro

# devkitA64 downgrades the SHARED target to a .a; the relink to a .so is separate.
make -f switch-so.mk NAME="$NAME"

echo
echo "OK -> $SRC/${NAME}_libretro.so"
echo "Copy to sdmc:/switch/onoke/cores/"
