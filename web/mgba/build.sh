#!/bin/bash
# build.sh <empty work folder>: builds the GBA core of `package/` from the public sources.
# Needs emsdk 6.0.5 active (emcc in PATH), git, cmake and ninja.
# Writes <folder>/mgba/build-wasm/wasm; with --install it also replaces `package/`.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"; W=$(cd "$1" && pwd)
[ -z "$(ls -A "$W")" ] || { echo "$W is not empty"; exit 1; }
emcc --version | grep -q 6.0.5 || echo "warning: only tested with emsdk 6.0.5"
git init -q "$W/mgba"; cd "$W/mgba"
git fetch -q --depth 1 https://github.com/thenick775/mgba.git 86d74811c72a87ac3312b39f6ecca6c3cf97844f
git checkout -q FETCH_HEAD
git apply "$HERE/mgba.patch"
mkdir build-wasm; cd build-wasm
# Always from an empty folder: configuring again turns the desktop program on, and it does not build.
emcmake cmake .. -G Ninja -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SDL=OFF >/dev/null
ninja -j"${JOBS:-4}"
ls -l wasm
if [ "${2:-}" = --install ]; then cp wasm/mgba.{d.ts,data,js,wasm,wrapper.js} "$HERE/package/"; fi
