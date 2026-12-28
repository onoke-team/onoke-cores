# Relinks Azahar's static libretro core (built by build-azahar.sh through CMake) as a
# dynamic aarch64 .so for onoke's Switch loader.
#
# Output: azahar_libretro.so -> sdmc:/switch/onoke/cores/
# Exports only retro_* symbols via version script so internal third-party libraries
# (fmt, boost, libressl, glad, etc.) never collide with onoke.nro.

DKA64      := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
CC         := $(DKA64)gcc
STRIP      := $(DKA64)strip
PICLIB     := $(DEVKITPRO)/devkitA64/aarch64-none-elf/lib/pic
LIBGCC_PIC := $(shell $(CC) -print-libgcc-file-name -fPIC -shared)
BUILD      := build-switch
PARTIAL    := $(firstword $(wildcard \
                $(BUILD)/src/citra_libretro/azahar_libretro.a \
                $(BUILD)/bin/Release/azahar_libretro.a \
                $(BUILD)/bin/azahar_libretro.a))
DEPS       := $(filter-out $(PARTIAL),$(shell find $(BUILD) -name '*.a' \
                ! -path '*/CMakeFiles/*' ! -name '*CMakeLTOTest*'))

azahar_libretro.so: $(PARTIAL)
	@test -n "$(PARTIAL)" || { echo "error: azahar_libretro.a not found under $(BUILD)"; exit 1; }
	@printf '{\n  global: retro_*;\n  local: *;\n};\n' > azahar.link.T
	$(CC) -shared -fPIC -nostdlib \
	  -Wl,--hash-style=sysv -Wl,--unresolved-symbols=ignore-all \
	  -Wl,-u,__stack_chk_fail -Wl,-u,__stack_chk_guard -Wl,-u,__gcc_personality_v0 \
	  -Wl,--version-script=azahar.link.T \
	  -L$(PICLIB) \
	  -Wl,--whole-archive $(PARTIAL) -Wl,--no-whole-archive \
	  -Wl,--start-group $(DEPS) -Wl,--end-group \
	  -lc -lm -lstdc++ -lsupc++ -latomic $(LIBGCC_PIC) \
	  -o $@
	@rm -f azahar.link.T
	@$(STRIP) --strip-debug $@
	@echo "OK -> $@ (copy to sdmc:/switch/onoke/cores/)"

clean:
	rm -f azahar_libretro.so azahar.link.T

.PHONY: clean
