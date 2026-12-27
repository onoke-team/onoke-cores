#!/bin/bash
# Compiles the JIT and runs it against the interpreter in node. test-psp.sh [rounds]
W=/opt/ejs-build-psp; . /opt/ejs-build/build/emsdk/emsdk_env.sh >/dev/null 2>&1; export PATH=$W/bin:$PATH
cd $W/compile/ppsspp/libretro
FL="$(emmake make platform=emscripten -n -W ../Core/MIPS/IR/IRInst.cpp 2>/dev/null | grep -m1 "o../Core/MIPS/IR/IRInst.o" | sed "s/ -c -o.*//; s/^[^ ]*emcc //; s/^[^ ]*em++ //")"
[ -n "$FL" ] || { echo sin opciones; exit 1; }
cp -u $W/compile/ppsspp/libretro/ppsspp_libretro_emscripten.bc $W/jit/core.a; cd $W/jit; for f in ../compile/ppsspp/Core/MIPS/IR/WasmJit.cpp test.cpp; do (cd $W/compile/ppsspp/libretro; em++ $FL -O2 -Wno-nontrivial-memcall -c -o $W/jit/$(basename $f .cpp).o $W/jit/$f) || exit 1; done
em++ -O1 -pthread -sALLOW_TABLE_GROWTH=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=402653184 -sMAXIMUM_MEMORY=4GB -sERROR_ON_UNDEFINED_SYMBOLS=0 -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 -o t.js test.o WasmJit.o core.a $W/compile/ppsspp/ffmpeg/linux/wasm32/lib/*.a -lz 2>&1 | grep -v "undefined symbol\|^emcc: warning" | head -20
timeout 60 /opt/ejs-build/build/emsdk/node/*/bin/node t.js ${1:-300} ${2:-1} 2>&1 | grep -v "missing function" | tail -60
