#!/bin/bash
# parte.sh: video and sound decoders in many small functions instead of a few huge ones.
# Safari optimizes a whole function at once, and the huge ones took hundreds of MB for a moment.
set -e
W=/opt/ejs-build-psp; . /opt/ejs-build/build/emsdk/emsdk_env.sh >/dev/null 2>&1; export PATH=$W/bin:$PATH
P=$W/compile/ppsspp; L=$P/ffmpeg/linux/wasm32/lib
SMALL="-O2 -mllvm -inline-threshold=${UMBRAL:-60} -mllvm -inlinehint-threshold=${UMBRAL:-60}"
cd $P/ffmpeg; [ -f $L/libavcodec.a.antes ] || cp $L/libavcodec.a $L/libavcodec.a.antes; cp $L/libavcodec.a.antes $L/libavcodec.a
for f in h264_mb h264_slice h264_loopfilter h264_cabac h264_cavlc h264_mvpred; do
 [ -f libavcodec/$f.c ] || continue
 C=$(emmake make -n -W libavcodec/$f.c libavcodec/$f.o 2>/dev/null | grep -m1 -- "-o libavcodec/$f.o" | sed 's/^.*emcc /emcc /; s/^[^e].*; emcc/emcc/')
 [ -n "$C" ] || C="emcc -I. -I./ $(sed -n 's/^CPPFLAGS=//p;s/^CFLAGS=//p' config.mak | tr '\n' ' ') -c -o libavcodec/$f.o libavcodec/$f.c"
 echo "$C" | cut -c1-160
 eval "$C -Dav_always_inline=inline $SMALL"; emar r $L/libavcodec.a libavcodec/$f.o; ls -la libavcodec/$f.o | cut -d' ' -f5-
done
cd $P/libretro
for f in ext/at3_standalone/atrac3plusdec ext/at3_standalone/atrac3plus ext/at3_standalone/atrac3plusdsp ext/at3_standalone/atrac3 Core/HW/Atrac3Standalone; do
 C=$(emmake make platform=emscripten -n -W ../$f.cpp 2>/dev/null | grep -m1 -- "-o \?../$f.o"); [ -n "$C" ] || { echo "sin orden $f"; exit 1; }
 eval "$C $SMALL"; ls -la ../$f.o | cut -d' ' -f5-
done
echo PARTIDO
