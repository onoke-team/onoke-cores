#!/bin/bash
# build.sh <empty work folder> [core...]: builds the SNES, NES and Mega Drive cores from the public sources.
# Needs emsdk 3.1.74 active (emcc in PATH), git, make and python3.
# Writes <folder>/out/<core>_libretro.js and .wasm (all three if none is named): they go in package/.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"; W=$(cd "$1" && pwd); shift
[ -z "$(ls -A "$W")" ] || { echo "$W is not empty"; exit 1; }
emcc --version | grep -q 3.1.74 || echo "warning: only tested with emsdk 3.1.74"
J=${JOBS:-4}
get() { git init -q "$W/$1"; git -C "$W/$1" fetch -q --depth 1 "$2" "$3"; git -C "$W/$1" checkout -q FETCH_HEAD; }
get RetroArch https://github.com/libretro/RetroArch.git 69a4f0ea1e8aaf442ae4858f2e7f2b31a1776576
git -C "$W/RetroArch" apply "$HERE/retroarch.patch"
RA="$W/RetroArch"; mkdir -p "$W/piece"
for f in start end; do emcc -O2 -c "$HERE/$f.c" -o "$W/piece/$f.o"; done
# RetroArch's own files. There is no core yet, so only the last step, joining them with it, cannot be done.
emmake make -C "$RA" -f Makefile.emscripten -k -j"$J" LIBRETRO=none TARGET=none.js >"$W/retroarch.log" 2>&1 || true
[ -f "$RA/obj-emscripten/retroarch.o" ]

# core <name> <Makefile> <folder of the Makefile> <console> <libretro file> <commit> <repository>
core() {
  local name=$1 makefile=$2 dir=$3 console=$4 file=$5 commit=$6 repo=$7
  get "$name" "$repo" "$commit"; cd "$W/$name/$dir"
  printf '\n#define ONOKE_%s\n#include "%s"\n' "$console" "$HERE/players.c" >> "$W/$name/$file"
  emmake make -j"$J" -f "$makefile" platform=emscripten CC="emcc -include $HERE/onoke_net.h" CXX="em++ -include $HERE/onoke_net.h" >"$W/$name.log" 2>&1
  cp ./*_libretro_emscripten.bc "$W/piece/all.a"
  python3 "$HERE/repes.py" "$W/piece/all.a" "$RA/obj-emscripten" | xargs -r emar d "$W/piece/all.a"
  emcc -O3 -I"$RA/libretro-common/include" -c "$HERE/onoke_net.c" -o "$W/piece/onoke_net.o"
  # In one piece, between start.c and end.c, so that onoke_net.c knows which variables are the core's.
  emcc -r -o "$W/piece/core.o" "$W/piece/start.o" "$W/piece/onoke_net.o" -Wl,--whole-archive "$W/piece/all.a" -Wl,--no-whole-archive "$W/piece/end.o"
  rm -f "$RA/libretro_emscripten.a" "$RA/libretro_emscripten.bc"; emar rcs "$RA/libretro_emscripten.a" "$W/piece/core.o"
  emmake make -C "$RA" -f Makefile.emscripten LIBRETRO="$name" TARGET="${name}_libretro.js" >"$W/$name-link.log" 2>&1
  mkdir -p "$W/out"; mv "$RA/${name}_libretro.js" "$RA/${name}_libretro.wasm" "$W/out/"; chmod 644 "$W/out/"*
}
[ $# -gt 0 ] || set -- snes9x fceumm genesis_plus_gx
for c in "$@"; do
  case $c in
    snes9x) core $c Makefile libretro SNES libretro/libretro.cpp 5a40cd5514e63e691e39141d64267798357a1424 https://github.com/libretro/snes9x.git ;;
    fceumm) core $c Makefile.libretro . NES src/drivers/libretro/libretro.c 5cd4a43e16a7f3cd35628d481c347a0a98cfdfa2 https://github.com/libretro/libretro-fceumm.git ;;
    genesis_plus_gx) core $c Makefile.libretro . MD libretro/libretro.c eca60fff0d097150e0d8ec3a160543ca2c31a74a https://github.com/libretro/Genesis-Plus-GX.git ;;
    *) echo "unknown core: $c"; exit 1 ;;
  esac
done
ls -l "$W/out"
