# Builds melonDS online (Nintendo DS: Nintendo WFC + Slot 2 + 2-8P wireless) as dynamic
# aarch64 .so modules for onoke's Switch loader:
#   - melonds_online_libretro.so  (visible DS console + WFC router)
#   - ds_alone.so                 (headless peer DS console loaded in parallel via DynLib)
#
# Usage (devkitPro's MSYS2 shell or devkitpro/devkita64 container):
#   make -f switch-so.mk -j4
# Output: melonds_online_libretro.so + ds_alone.so -> sdmc:/switch/onoke/cores/

DKA64      := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
CC         := $(DKA64)gcc
LIBGCC     := $(shell $(CC) -print-libgcc-file-name)
NAME       ?= melonds_online
PARTIAL    := $(NAME)_libretro_libnx.a
ALONE_A    := ds_alone_libnx.a

all: $(NAME)_libretro.so ds_alone.so

$(NAME)_libretro.so:
	$(MAKE) platform=libnx clean
	$(MAKE) platform=libnx TARGET_NAME=$(NAME) HAVE_OPENGL=0 BASKE_LIBRETRO_COMMON=1 -j4
	$(CC) -shared -fPIC -nostdlib \
	  -Wl,--hash-style=sysv -Wl,--unresolved-symbols=ignore-all \
	  -Wl,--whole-archive $(PARTIAL) -Wl,--no-whole-archive \
	  -Wl,--version-script=src/libretro/link.T \
	  -o $@ -lstdc++ -lsupc++ $(LIBGCC)
	@$(DKA64)strip --strip-debug $@
	@echo "OK -> $@"

ds_alone.so: $(NAME)_libretro.so
	$(MAKE) platform=libnx clean
	$(MAKE) platform=libnx ONOKE_ALONE=1 HAVE_OPENGL=0 BASKE_LIBRETRO_COMMON=1 -j4
	@printf '{\n  global: onoke_alone_*; onoke_room_*; onoke_slot2_*;\n  local: *;\n};\n' > ds_alone.link.T
	$(CC) -shared -fPIC -nostdlib \
	  -Wl,--hash-style=sysv -Wl,--unresolved-symbols=ignore-all \
	  -Wl,--whole-archive $(ALONE_A) -Wl,--no-whole-archive \
	  -Wl,--version-script=ds_alone.link.T \
	  -o $@ -lstdc++ -lsupc++ $(LIBGCC)
	@rm -f ds_alone.link.T
	@$(DKA64)strip --strip-debug $@
	@echo "OK -> $@"

clean:
	$(MAKE) platform=libnx clean
	rm -f $(NAME)_libretro.so ds_alone.so ds_alone.link.T

.PHONY: all clean
