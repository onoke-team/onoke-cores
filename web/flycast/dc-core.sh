#!/bin/bash
# dc-core.sh: compiles Flycast for the web (CMake, no threads). Writes only in /opt/ejs-build-dc.
set -e
W=/opt/ejs-build-dc
. /opt/ejs-build/build/emsdk/emsdk_env.sh >/dev/null 2>&1
# The compiler's cache of system libraries, kept in this folder too.
[ -d $W/cache ] || cp -a "$(em-config CACHE)" $W/cache
export EM_CACHE=$W/cache TMPDIR=$W/tmp
mkdir -p $W/source/core/rec-wasm $W/obj $W/tmp
cp $W/port/patches/{rec_wasm.cpp,wasm_emit.h,wasm_module_builder.h,fly_instrument.h} $W/source/core/rec-wasm/
cd $W/obj
F="-DJIT_PROD_BUILD=1 -DFLY_RELEASE_BUILD=1 $EXTRA_CF"
[ -f Makefile ] || nice emcmake cmake $W/source -DCMAKE_BUILD_TYPE=Release -DLIBRETRO=ON -DUSE_GLES=ON -DCMAKE_C_FLAGS="$F" -DCMAKE_CXX_FLAGS="$F" 2>&1
nice emmake make -j6 2>&1
ls -la $W/obj/*.a
echo NUCLEO LISTO
