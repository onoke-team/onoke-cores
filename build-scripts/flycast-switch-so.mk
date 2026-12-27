# Relinks upstream flyinghead/flycast's combined static library (built by build-flycast.sh
# through CMake) as a dynamic aarch64 .so for onoke's Switch loader.
#
# Output: flycast_libretro.so -> sdmc:/switch/onoke/cores/
# Exports both retro_* and __libnx_exception_handler (needed by shell/switch/libnx_vmem.cpp
# to handle fastmem page faults).

DKA64   := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
CC      := $(DKA64)gcc
STRIP   := $(DKA64)strip
LIBGCC  := $(shell $(CC) -print-libgcc-file-name)
PARTIAL := build-nx/flycast_libretro_libnx.a

flycast_libretro.so: $(PARTIAL)
	@printf '{\n  global: retro_*; __libnx_exception_handler;\n  local: *;\n};\n' > flycast.link.T
	$(CC) -shared -fPIC -nostdlib \
	  -Wl,--hash-style=sysv -Wl,--unresolved-symbols=ignore-all \
	  -Wl,--whole-archive $(PARTIAL) -Wl,--no-whole-archive \
	  -Wl,--version-script=flycast.link.T \
	  -L$(DEVKITPRO)/portlibs/switch/lib -lz \
	  -o $@ -lstdc++ -lsupc++ $(LIBGCC)
	@rm -f flycast.link.T
	@$(STRIP) --strip-debug $@
	@echo "OK -> $@ (copy to sdmc:/switch/onoke/cores/)"

clean:
	rm -f flycast_libretro.so flycast.link.T

.PHONY: clean
