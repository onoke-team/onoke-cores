#!/bin/bash
# Recompiles what the JIT touches, for release, and links. core-psp.sh <name>
set -e
W=/opt/ejs-build-psp; . /opt/ejs-build/build/emsdk/emsdk_env.sh >/dev/null 2>&1; export PATH=$W/bin:$PATH
cd $W/compile/ppsspp
rm -f Core/MIPS/IR/{IRInst,IRInterpreter,IRJit,WasmJit}.o Core/MIPS/MIPS.o Core/MIPS/JitCommon/JitCommon.o libretro/libretro.o libretro/*.bc
cd libretro; nice emmake make platform=emscripten -j3 PLATCFLAGS="-msimd128 -msse3 -mssse3 -msse4.1 -pthread -D__EMSCRIPTEN__ -DNO_MMAP -O3"
nice /root/link-psp.sh $1 -s ALLOW_TABLE_GROWTH=1 -s ASYNCIFY_REMOVE=@$W/remove.txt
