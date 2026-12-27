#!/bin/bash
# link-psp.sh <name> <extra link flags>: links the compiled core into out/<name>.data
set -e
SRC=/opt/ejs-build/build; W=/opt/ejs-build-psp; N=$1; shift; R=$W/link-$N; P=$W/compile/ppsspp
. $SRC/emsdk/emsdk_env.sh >/dev/null 2>&1; export PATH=$W/bin:$PATH BINARYEN_CORES=${CORES:-2}
[ -d $R/RetroArch ] || { mkdir -p $R/EmulatorJS/data/cores; cp -a $W/compile/RetroArch $R/; }
cp $W/compile/RetroArch/Makefile.emulatorjs $R/RetroArch/
cd $R/RetroArch/emulatorjs; rm -f *.bc; cp $P/libretro/*.bc .; cp $P/ffmpeg/linux/wasm32/lib/*.a $R/RetroArch/ffmpeg/; rm -f $R/EmulatorJS/data/cores/*
EXTRA_LD="$*" emmake ./build-emulatorjs.sh --threads
cd $R; rm -rf m; mkdir m; cd m; 7z x -y $W/nightly.data core.json license.txt build.json >/dev/null; cp $R/EmulatorJS/data/cores/ppsspp-thread-wasm.data $W/out/$N.data; 7z a -t7z $W/out/$N.data core.json license.txt build.json >/dev/null; ls -l $W/out/$N.data; echo LINK $N DONE
