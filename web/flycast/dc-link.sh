#!/bin/bash
# dc-link.sh: recompiles what changed in Flycast and links it with RetroArch.
# Writes only in /opt/ejs-build-dc. NAME = output name, EXTRA = more link flags.
set -e
W=/opt/ejs-build-dc
. /opt/ejs-build/build/emsdk/emsdk_env.sh >/dev/null 2>&1
export EM_CACHE=$W/cache TMPDIR=$W/tmp BINARYEN_CORES=4
N=${NAME:-dc-1}
mkdir -p $W/out $W/tmp
cd $W/obj && nice emmake make -j6 2>&1 | grep -vE "Built target|^\[ *[0-9]+%\] Built|Consolidate|Leaving|Entering" || true
[ -d $W/RetroArch ] || { cp -a /opt/ejs-build-ps1/compile/RetroArch $W/RetroArch; rm -rf $W/RetroArch/obj-emscripten $W/RetroArch/libretro_emscripten.*; }

# RetroArch's own table of GL functions is shorter than the one Flycast needs.
M=$W/RetroArch/Makefile.emulatorjs
grep -q 'filter-out %/glsym_es3.o' $M || sed -i 's|^RARCH_OBJ := .*|RARCH_OBJ := $(filter-out %/glsym_es3.o,$(addprefix $(OBJDIR)/,$(OBJ)))|' $M
sed -i 's|^   LDFLAGS += -O3.*|   LDFLAGS += -O3 $(EXTRA_LD)|' $M

cp $W/obj/libflycast_libretro_emscripten.a $W/tmp/core.a
emar d $W/tmp/core.a file_path.c.o
emcc -O3 -c $W/onoke_stubs.c -o $W/tmp/onoke_stubs.o
cd $W/RetroArch
cp $W/tmp/core.a libretro_emscripten.a
# retroarch.c uses setjmp, which has to go the same way as the core's exceptions (onoke-eh).
E=$(find obj-emscripten -name retroarch.o | head -1)
if [ ! -f obj-emscripten/.eh ]; then
rm -f $E; grep -q EHFLAGS Makefile.emulatorjs || sed -i '335s|(DEFINES) -c|(DEFINES) $(EHFLAGS) -c|' Makefile.emulatorjs
  touch obj-emscripten/.eh
fi
LIBS="$W/tmp/onoke_stubs.o $(find $W/obj -name '*.a' ! -name 'libflycast_libretro_emscripten.a' | sort | tr '\n' ' ')"
nice emmake make -f Makefile.emulatorjs -j6 HAVE_7ZIP=0 HAVE_CHD=0 HAVE_THREADS=0 ASYNC=0 HAVE_OPENGLES3=1 \
  STACK_SIZE=4194304 INITIAL_HEAP=${HEAP:-268435456} HAVE_AL=0 HAVE_RWEBAUDIO=1 TARGET=flycast_libretro.js \
  EHFLAGS="-fwasm-exceptions -sSUPPORT_LONGJMP=wasm" EXTRA_LD="$LIBS -fwasm-exceptions -s ALLOW_TABLE_GROWTH=1 $EXTRA" 2>&1 | grep -vE "^(CC|CXX) " | cut -c1-600
rm -rf $W/tmp/data && mkdir -p $W/tmp/data && cd $W/tmp/data
mv $W/RetroArch/flycast_libretro.js $W/RetroArch/flycast_libretro.wasm .
cp $W/source/LICENSE license.txt
echo '{"name":"flycast","extensions":["chd","cdi","gdi","cue","m3u","iso"],"options":{"defaultWebGL2":true,"requiresWebgl2":true},"save":"srm","license":"license.txt","repo":"https://github.com/flyinghead/flycast"}' > core.json
echo '{"minimumEJSVersion":"4.3.0","version":"2.0.3"}' > build.json
rm -f $W/out/$N.data; 7z a -t7z $W/out/$N.data ./* >/dev/null
ls -l $W/out/$N.data flycast_libretro.wasm
echo ENLACE $N LISTO
