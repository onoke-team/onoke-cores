#!/bin/bash
# PPSSPP for the web, in its own folder. Usage: build-psp.sh [ffmpeg] [core] [link]
set -e
SRC=/opt/ejs-build/build; W=/opt/ejs-build-psp
mkdir -p $W/compile/EmulatorJS/data/cores $W/bin $W/out/reports
[ -d $W/compile/RetroArch ] || cp -a $SRC/compile/RetroArch $W/compile/
[ -e $W/compile/ppsspp ] || mv $W/ppsspp $W/compile/ppsspp
printf "#!/bin/sh\necho 3\n" > $W/bin/nproc; chmod +x $W/bin/nproc
. $SRC/emsdk/emsdk_env.sh >/dev/null 2>&1
export PATH=$W/bin:$PATH
P=$W/compile/ppsspp
for step in ${@:-ffmpeg core link}; do case $step in
ffmpeg) cd $P/ffmpeg; cp ../libretro/emscripten/linux_wasm32.sh .; bash linux_wasm32.sh;;
core) cd $P
  sed -i "s|return getauxval(hwcap_type);|return 1;|g; s|#include <sys/auxv.h>||g" ext/cpu_features/src/hwcaps.c
  sed -i "s|#ifndef __linux__|#ifdef SO_NOSIGPIPE|g" ext/aemu_postoffice/client/sock_impl_linux.c
  [ -d ext/armips/ext/filesystem/include ] || { rm -rf ext/armips/ext/filesystem; git clone -q --depth 1 https://github.com/gulrak/filesystem.git ext/armips/ext/filesystem; }
  cd libretro; rm -f *.bc; emmake make platform=emscripten -j3;;
link) R=$W/compile/RetroArch; cd $R/emulatorjs; rm -f *.bc; cp $P/libretro/*.bc $P/ffmpeg/linux/wasm32/lib/*.a .; rm -rf $R/ffmpeg; mkdir -p $R/ffmpeg; cp $P/libretro/*.bc $P/ffmpeg/linux/wasm32/lib/*.a $R/ffmpeg/
  emmake ./build-emulatorjs.sh $([ -n "$KEEP" ] || echo --clean) --threads; ls -l $W/compile/EmulatorJS/data/cores;;
esac; echo "STEP $step DONE $(date)"; done; echo ALL DONE
