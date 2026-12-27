# Builds Azahar (Nintendo 3DS) as a dynamic aarch64 .so for onoke's loader.
#
# Usage (devkitPro's MSYS2 shell, with DEVKITPRO set, from extern/azahar-switch/):
#   make -f azahar-switch-so.mk -j8
# Output: azahar_libretro.so  -> sdmc:/switch/onoke/cores/
#
# NOT the classic pattern (make platform=libnx / STATIC_LINKING=1): Azahar is pure CMake,
# with no libnx target of its own. "citra_libretro SHARED" downgrades silently to STATIC
# for an unrecognized CMAKE_SYSTEM_NAME (see the CMake author warning in the configure log)
# -- the resulting .a still has to be relinked by hand into a real .so, same idea as the
# other cores, different mechanics to get there.
#
# STATUS (see patches/README.md, "azahar/*.patch" section): this relinks clean -- only the
# known-harmless weak symbols are left unresolved against onoke.elf. It has never been
# copied to the console. Not yet wired into tools/cores.py / cores.lock.json on purpose.

DKA64   := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
CC      := $(DKA64)gcc
PICLIB  := $(DEVKITPRO)/devkitA64/aarch64-none-elf/lib/pic
LIBGCC_PIC := $(shell $(CC) -print-libgcc-file-name -fPIC -shared)
BUILD   := build-switch
PARTIAL := $(BUILD)/src/citra_libretro/azahar_libretro.a

# Every static library CMake produces that citra_libretro depends on. If a fresh configure
# adds/removes an external, this list needs the same edit (compare against
# `find $(BUILD) -iname '*.a'`, minus the two _CMakeLTOTest scratch archives).
DEPS := \
  $(BUILD)/externals/dynarmic/src/dynarmic/libdynarmic.a \
  $(BUILD)/externals/dynarmic/externals/mcl/src/libmcl.a \
  $(BUILD)/externals/cryptopp/libcryptopp.a \
  $(BUILD)/externals/enet/libenet.a \
  $(BUILD)/externals/faad2/libfaad2.a \
  $(BUILD)/externals/fmt/libfmt.a \
  $(BUILD)/externals/glad/libglad.a \
  $(BUILD)/externals/libboost_iostreams.a \
  $(BUILD)/externals/libboost_serialization.a \
  $(BUILD)/externals/libressl/crypto/libcrypto.a \
  $(BUILD)/externals/libressl/ssl/libssl.a \
  $(BUILD)/externals/libzstd_seekable.a \
  $(BUILD)/externals/lodepng/liblodepng.a \
  $(BUILD)/externals/soundtouch/libSoundTouch.a \
  $(BUILD)/externals/teakra/src/libteakra.a \
  $(BUILD)/externals/xxHash/cmake_unofficial/libxxhash.a \
  $(BUILD)/externals/zstd/build/cmake/lib/libzstd.a \
  $(BUILD)/src/audio_core/libaudio_core.a \
  $(BUILD)/src/common/libcitra_common.a \
  $(BUILD)/src/core/libcitra_core.a \
  $(BUILD)/src/network/libnetwork.a \
  $(BUILD)/src/video_core/libvideo_core.a

azahar_libretro.so: $(PARTIAL)
	# -nostdlib: this loader supplies its own crt/startup, same as every other core here.
	# -lc -lm -lstdc++ -lsupc++ + $(LIBGCC_PIC): without these, ~8 real symbols (reallocarray,
	# strlcat, strsep, timingsafe_bcmp/memcmp, explicit_bzero, lrintf, putc_unlocked) are left
	# unresolved -- -nostdlib drops the C library GCC would otherwise link automatically.
	#
	# -Wl,-u,__stack_chk_fail -Wl,-u,__stack_chk_guard -Wl,-u,__gcc_personality_v0: none of
	# this project's own object files reference these three directly (confirmed with `nm
	# --undefined-only` across every .a here -- 0 hits), yet the finished .so needs them and
	# onoke.elf does not export them, so leaving them out is not silently fine, it is a
	# symbol the loader cannot resolve at runtime. Forcing them as wanted is what makes the
	# linker actually pull the objects that define them out of libc.a/libgcc.a. Whichever
	# object first references them by relocation is buried deep enough (compiler-inserted
	# stack-protector and C++ EH-unwind glue, not this codebase's own code) that no amount of
	# per-archive `nm` scanning surfaced it -- -Wl,-u sidesteps needing to know which.
	#
	# $(PICLIB): NOT what fixed the three symbols above (they exist identically in the non-PIC
	# libc.a/libgcc.a too -- verified with nm on both). Kept anyway: it is still the
	# technically-correct search path for a -fPIC -shared link, and it is where libstdc++.a
	# and libsupc++.a's PIC-relocatable variants live.
	$(CC) -shared -fPIC -nostdlib \
	  -Wl,--hash-style=sysv -Wl,--unresolved-symbols=ignore-all \
	  -Wl,-u,__stack_chk_fail -Wl,-u,__stack_chk_guard -Wl,-u,__gcc_personality_v0 \
	  -L$(PICLIB) \
	  -Wl,--whole-archive $(PARTIAL) -Wl,--no-whole-archive \
	  -Wl,--start-group $(DEPS) -Wl,--end-group \
	  -lc -lm -lstdc++ -lsupc++ $(LIBGCC_PIC) \
	  -o $@
	@echo "OK -> $@ (strip --strip-debug before copying to sdmc:/switch/onoke/cores/)"

$(PARTIAL): FORCE
	@if [ ! -d $(BUILD) ]; then \
	    $(DEVKITPRO)/msys2/usr/bin/cmake.exe -S . -B $(BUILD) \
	      -DCMAKE_TOOLCHAIN_FILE=$(DEVKITPRO)/cmake/Switch.cmake \
	      -DCMAKE_BUILD_TYPE=Release -DCMAKE_DEPENDS_USE_COMPILER=OFF \
	      -DENABLE_LIBRETRO=ON -DENABLE_QT=OFF -DENABLE_SDL2=OFF \
	      -DENABLE_WEB_SERVICE=OFF -DENABLE_TESTS=OFF -DENABLE_CUBEB=OFF \
	      -DENABLE_VULKAN=OFF; \
	fi
	$(MAKE) -C $(BUILD) -j8 citra_libretro

FORCE:

clean:
	rm -rf $(BUILD) azahar_libretro.so azahar_libretro.stripped.so

.PHONY: clean FORCE
