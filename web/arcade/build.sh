#!/bin/bash
# build.sh <empty work folder> [core...]: builds the arcade cores served at /ejs-psx/cores from the public sources.
# Needs emsdk 3.1.74 active (emcc in PATH), git, make, perl, python3 and 7z.
# Writes <folder>/<core>-wasm.data for each of the five (all of them if none is named).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"; W=$(cd "$1" && pwd); shift
[ -z "$(ls -A "$W")" ] || { echo "$W is not empty"; exit 1; }
emcc --version | grep -q 3.1.74 || echo "warning: only tested with emsdk 3.1.74"
get() { git init -q "$W/$1"; git -C "$W/$1" fetch -q --depth 1 "$2" "$3"; git -C "$W/$1" checkout -q FETCH_HEAD; git -C "$W/$1" apply "$HERE/$4.patch"; }
get compile/RetroArch https://github.com/EmulatorJS/RetroArch.git 97f2cfa65d01d57406e4ce9459242c8ada7c7e3b retroarch
mkdir -p "$W/compile/EmulatorJS/data/cores" "$W/piece"
export CORE_HEAP=134217728 BINARYEN_CORES="${BINARYEN_CORES:-3}"
for f in start end; do emcc -O2 -c "$HERE/$f.c" -o "$W/piece/$f.o"; done
# RetroArch's own files, all of them, for repes.py: the build of some cores leaves out part. There is
# no core yet, so only the last step, joining them with it, cannot be done.
emmake make -C "$W/compile/RetroArch" -f Makefile.emulatorjs -k -j"${JOBS:-4}" HAVE_7ZIP=1 HAVE_CHD=1 HAVE_OPENGLES3=1 TARGET=none.js || true
cp -R "$W/compile/RetroArch/obj-emscripten" "$W/piece/retroarch"
[ -f "$W/piece/retroarch/libretro-common/formats/libchdr/libchdr_chd.o" ]

# core <name> <folder of the Makefile> <Makefile> <folder of onoke_net.c> [make arguments], from COMMIT of REPO
core() {
  local name=$1 at="$W/compile/$1" dir=$2 makefile=$3 net=$4; shift 4
  get "compile/$name" "$REPO" "$COMMIT" "$name"
  cp "$HERE"/onoke_net.* "$at/$net/"; cd "$at/$dir"
  if [ "$name" = fbneo_neogeo ]; then emmake make generate-files platform=emscripten "$@"; fi
  emmake make -j"${JOBS:-4}" -f "$makefile" platform=emscripten "$@"
  # In one piece, between start.c and end.c, so that onoke_net.c knows which variables are the core's.
  cp ./*_libretro_emscripten.bc "$W/piece/all.a"
  python3 "$HERE/repes.py" "$W/piece/all.a" "$W/piece/retroarch" | xargs -r emar d "$W/piece/all.a"
  emcc -r -o "$W/piece/core.o" "$W/piece/start.o" -Wl,--whole-archive "$W/piece/all.a" -Wl,--no-whole-archive "$W/piece/end.o"
  cd "$W/compile/RetroArch/emulatorjs"; rm -f ./*.bc
  emar rcs "${name}_libretro_emscripten.bc" "$W/piece/core.o"
  emmake ./build-emulatorjs.sh; rm -f ./*.bc
  mv "$W/compile/EmulatorJS/data/cores/$name-wasm.data" "$W/"
  (cd "$HERE/meta/$name" && 7z a -t7z "$W/$name-wasm.data" core.json license.txt build.json >/dev/null)
}
[ $# -gt 0 ] || set -- mame2003 mame2003_plus mame2003_plus_new fbalpha2012_cps2 fbneo_neogeo
for c in "$@"; do
  case $c in
    mame2003) REPO=https://github.com/libretro/mame2003-libretro.git COMMIT=6db8b53904ec210b09f998b9e2299d650c6d7614
      core $c . Makefile src/mame2003 ;;
    mame2003_plus) REPO=https://github.com/EmulatorJS/mame2003-plus-libretro.git COMMIT=3a72dae33dfae65871158f03dbc1e849d74b4060
      core $c . Makefile src/mame2003 ;;
    mame2003_plus_new) REPO=https://github.com/libretro/mame2003-plus-libretro.git COMMIT=b713018f26dcc26c68bbca8cbe1665fd21a42388
      core $c . Makefile src/mame2003 ;;
    fbalpha2012_cps2) REPO=https://github.com/EmulatorJS/fbalpha2012_cps2.git COMMIT=3fb5b89d2ab719e45e814e1ad0b5ff721bffdff2
      core $c . makefile.libretro src/burner/libretro ;;
    fbneo_neogeo) REPO=https://github.com/EmulatorJS/FBNeo.git COMMIT=dedd04f2de6423970e18a586991f87812034dc4f
      core $c src/burner/libretro Makefile src/burner/libretro SUBSET=neogeo ;;
    *) echo "unknown core: $c"; exit 1 ;;
  esac
done
ls -l "$W"/*.data
