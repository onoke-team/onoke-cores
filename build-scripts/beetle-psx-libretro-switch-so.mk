# Builds Beetle PSX HW (PlayStation, online rooms compatible with web) as a dynamic
# aarch64 .so for onoke's Switch loader.
#
# Usage (devkitPro's MSYS2 shell or devkitpro/devkita64 container):
#   make -f switch-so.mk -j4
#   make -f switch-so.mk -j4 NAME=mednafen_psx_hw_online HAVE_LIGHTREC=0
# Output: mednafen_psx_hw_online_libretro.so -> sdmc:/switch/onoke/cores/
#
# Uses desktop OpenGL via libretro-common's switch/nx_glsym.h + glsym_gl.c (matching
# Onoke's Switch GLAD/OpenGL context) and defaults to HAVE_LIGHTREC=0 for bit-for-bit
# cycle parity with web's WASM JIT. Pass HAVE_LIGHTREC=1 to test Lightrec on Switch.

DKA64         := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
CC            := $(DKA64)gcc
LIBGCC        := $(shell $(CC) -print-libgcc-file-name)
NAME          ?= mednafen_psx_hw_online
HAVE_LIGHTREC ?= 0
PARTIAL       := $(NAME)_libretro_libnx.a

$(NAME)_libretro.so: $(PARTIAL)
	$(CC) -shared -fPIC -nostdlib \
	  -Wl,--hash-style=sysv -Wl,--unresolved-symbols=ignore-all \
	  -Wl,--whole-archive $(PARTIAL) -Wl,--no-whole-archive \
	  -Wl,--version-script=link.T \
	  -o $@ -lstdc++ -lsupc++ $(LIBGCC)
	@$(DKA64)strip --strip-debug $@
	@echo "OK -> $@ (copy to sdmc:/switch/onoke/cores/)"

$(PARTIAL): FORCE
	$(MAKE) platform=libnx TARGET_NAME=$(NAME) HAVE_OPENGL=1 GLES=0 GLES3=0 HAVE_VULKAN=0 HAVE_LIGHTREC=$(HAVE_LIGHTREC) BASKE_LIBRETRO_COMMON=1 -j4

FORCE:

clean:
	$(MAKE) platform=libnx TARGET_NAME=$(NAME) clean
	rm -f $(NAME)_libretro.so

.PHONY: clean FORCE
