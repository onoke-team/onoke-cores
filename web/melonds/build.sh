#!/bin/bash
# build.sh <empty work folder>: builds the DS core served at /ejs-psx/cores from the public sources.
# Needs emsdk 3.1.74 active (emcc in PATH), git, make, python3 and 7z.
# Writes <folder>/melonds-wasm.data, <folder>/melonds-thread-wasm.data and <folder>/ds-alone.{mjs,wasm}
# CXXFLAGS=-DDS2D_VERIFY or -DDS_VERIFY builds the checks the README tells about.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"; W=$(cd "$1" && pwd)
[ -z "$(ls -A "$W")" ] || { echo "$W is not empty"; exit 1; }
emcc --version | grep -q 3.1.74 || echo "warning: only tested with emsdk 3.1.74"
get() { git init -q "$W/$1"; git -C "$W/$1" fetch -q --depth 1 "$2" "$3"; git -C "$W/$1" checkout -q FETCH_HEAD; }
get compile/melonds https://github.com/EmulatorJS/melonDS.git 18a057d372783b42d7e297b8731f3c3d673cdcab
get compile/RetroArch https://github.com/EmulatorJS/RetroArch.git 97f2cfa65d01d57406e4ce9459242c8ada7c7e3b
git -C "$W/compile/melonds" apply "$HERE/melonds.patch"
git -C "$W/compile/RetroArch" apply "$HERE/retroarch.patch"
cp "$HERE"/ARMInterpreter?.cpp "$W/compile/melonds/src/"
mkdir -p "$W/compile/EmulatorJS/data/cores"
export CORE_HEAP=134217728 BINARYEN_CORES="${BINARYEN_CORES:-3}"
for v in normal threads; do
  make=(); link=(); name=melonds-wasm.data
  [ $v = threads ] && { make=(EMULATORJS_THREADS=1); link=(--threads); name=melonds-thread-wasm.data; }
  cd "$W/compile/melonds"
  emmake make -f Makefile platform=emscripten clean >/dev/null
  emmake make -j"${JOBS:-4}" -f Makefile platform=emscripten ${make[@]+"${make[@]}"} INITIAL_HEAP=268435456 AUTO_MEMORY_GROWTH=1
  mv ./*.bc ../RetroArch/emulatorjs/; cd ../RetroArch/emulatorjs
  emmake ./build-emulatorjs.sh --clean ${link[@]+"${link[@]}"}
  rm -f ./*.bc; cp "$W/compile/EmulatorJS/data/cores/$name" "$W/"
  (cd "$HERE/meta" && 7z a -t7z "$W/$name" core.json license.txt build.json >/dev/null)
done
# The console without a screen, for the other players of a room: goes in package/.
cd "$W/compile/melonds"
emmake make -f Makefile platform=emscripten clean >/dev/null
emmake make -j"${JOBS:-4}" -f Makefile platform=emscripten ONOKE_ALONE=1
em++ -O3 -msimd128 -Wl,--whole-archive onoke_alone.a -Wl,--no-whole-archive -o "$W/ds-alone.mjs" \
  -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=67108864 -sFORCE_FILESYSTEM \
  -sEXPORTED_RUNTIME_METHODS=FS,HEAPU8,stringToNewUTF8 -sEXPORTED_FUNCTIONS=_malloc,_free
ls -l "$W"/*.data "$W"/ds-alone.*
