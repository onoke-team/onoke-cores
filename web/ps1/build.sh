#!/bin/bash
# build.sh <empty work folder>: builds the PS1 core served at /ejs-psx/cores from the public sources.
# Needs emsdk 3.1.74 active (emcc in PATH), git, make, python3 and 7z. Writes <folder>/mednafen_psx_hw-wasm.data
# WJ_FLAGS='-DWJ_TRACE' adds traces and lets globalThis.__nojit=1 turn the JIT off, to compare with the interpreter.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"; W=$(cd "$1" && pwd)
[ -z "$(ls -A "$W")" ] || { echo "$W is not empty"; exit 1; }
emcc --version | grep -q 3.1.74 || echo "warning: only tested with emsdk 3.1.74"
get() { git init -q "$W/$1"; git -C "$W/$1" fetch -q --depth 1 "$2" "$3"; git -C "$W/$1" checkout -q FETCH_HEAD; }
get compile/mednafen_psx_hw https://github.com/EmulatorJS/beetle-psx-libretro.git 779b8942761ae6a1d5857e480325ddaf80ed06d7
get compile/RetroArch https://github.com/EmulatorJS/RetroArch.git 97f2cfa65d01d57406e4ce9459242c8ada7c7e3b
git -C "$W/compile/mednafen_psx_hw" apply "$HERE/beetle.patch"
git -C "$W/compile/RetroArch" apply "$HERE/retroarch.patch"
cp "$HERE"/wasm_jit.* "$W/compile/mednafen_psx_hw/mednafen/psx/"
mkdir -p "$W/compile/EmulatorJS/data/cores"
export WJ_FLAGS="${WJ_FLAGS-}" CORE_HEAP=201326592 EXTRA_LD="-s ALLOW_TABLE_GROWTH=1" BINARYEN_CORES="${BINARYEN_CORES:-3}"
cd "$W/compile/mednafen_psx_hw"
emmake make -j"${JOBS:-4}" -f Makefile platform=emscripten INITIAL_HEAP=268435456 AUTO_MEMORY_GROWTH=1
mv ./*.bc ../RetroArch/emulatorjs/; cd ../RetroArch/emulatorjs
emmake ./build-emulatorjs.sh --clean
cp "$W/compile/EmulatorJS/data/cores/mednafen_psx_hw-wasm.data" "$W/"
cd "$HERE/meta" && 7z a -t7z "$W/mednafen_psx_hw-wasm.data" core.json license.txt build.json >/dev/null
ls -l "$W/mednafen_psx_hw-wasm.data"
