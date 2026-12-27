#!/usr/bin/env python3
"""patch-onoke.py <flycast source>: what Onoke changes on top of flycast-wasm.

- No network: the port's performance recorder (POST /hudlog) and its on-page counter go.
- Sound goes through libretro, as in every other core, so the volume, the iPhone's silent
  switch and fast forward keep working; the port opened an AudioWorklet of its own.
- One retro_run is one frame: RetroArch already paces the core by its sound.
"""
import sys

ROOT = sys.argv[1]


def cut(path, start, end, new=''):
    """Replaces from `start` up to `end` (kept). Both must be there once after `start`."""
    p = f'{ROOT}/{path}'
    s = open(p, newline='').read()
    crlf = '\r\n' in s
    s = s.replace('\r\n', '\n')
    if s.count(start) != 1:
        if start not in s:
            print('already done:', path, repr(start[:50]))
            return
        raise SystemExit(f'{path}: {s.count(start)} times {start[:60]!r}')
    a = s.index(start)
    b = s.index(end, a + len(start))
    s = s[:a] + new + s[b:]
    open(p, 'w', newline='').write(s.replace('\n', '\r\n') if crlf else s)
    print('done:', path, repr(start[:50]))


AUDIO = 'shell/libretro/audiostream.cpp'
cut(AUDIO, '#ifdef __EMSCRIPTEN__\n#include <emscripten.h>\n/* ★ AudioWorklet ring-buffer sink',
    'size_t retro_audio_buffer_capacity(void)')
cut(AUDIO, '#ifdef __EMSCRIPTEN__\n\t/* AudioWorklet sink', '\twhile (num_frames > 0)\n')

RETRO = 'shell/libretro/libretro.cpp'
cut(RETRO, '// FLY_RELEASE_BUILD: public-release artifact switch', '#include <cstdio>\n')
cut(RETRO, '#ifdef __EMSCRIPTEN__\n// Duration of the previous retro_run', 'void retro_run()\n')
cut(RETRO, '#ifdef __EMSCRIPTEN__\n\t// ★ WALL-CLOCK PACER', '\tbool updated = false;\n')
cut(RETRO, '#ifdef __EMSCRIPTEN__\n\t\t\t// Wall-clock pacer: 0 frames', '\t\t}\n\t} catch (const FlycastException& e) {',
    '\t\t\tstartTime = sh4_sched_now64();\n\t\t\temu.render();\n')

# The port timed itself with four calls out to JavaScript per sound sample (176,000 a second),
# into a counter declared in the wrong namespace: it wrote to address 0.
AICA = 'core/hw/aica/aica.cpp'
cut(AICA, '#ifdef __EMSCRIPTEN__\n\t// Render-phase timer [5]', '\n\treturn AICA_TICK;', '\tarm::run(1);\n')
cut(AICA, '#ifdef __EMSCRIPTEN__\n\textern double g_fly_rp[10];', '\tfor (auto& timer : timers)')
cut(AICA, '#ifdef __EMSCRIPTEN__\n\tg_fly_rp[5] +=', '}\n\nstatic void AicaInternalDMA')
cut('core/hw/pvr/ta_util.cpp', '#ifdef __EMSCRIPTEN__\n\t// Render-phase timer [1]', '\n\tconst PolyParam * const pp_base')
GLES = 'core/rend/gles/gles.cpp'
cut(GLES, '#ifdef __EMSCRIPTEN__\n\t{\n\t\tdouble t0 = emscripten_get_now();\n\t\tta_parse', '}\n\nstatic void upload_vertex_indices',
    '\tta_parse(ctx, gl.prim_restart_fixed_supported || gl.prim_restart_supported);\n')
cut(GLES, '#ifdef __EMSCRIPTEN__\n\t// RAII: renderFrame', '\tif (!config::EmulateFramebuffer)\n')



def sub(path, pairs):
    """Replaces each text, which must be there the given number of times."""
    p = f'{ROOT}/{path}'
    s = open(p, newline='').read()
    if 'onoke' in s:
        print('already done:', path)
        return
    for old, new, times in pairs:
        if s.count(old) != times:
            raise SystemExit(f'{path}: {s.count(old)} times {old[:60]!r}')
        s = s.replace(old, new)
    open(p, 'w', newline='').write(s)
    print('done:', path)


# Memory card A1 is the game's save, handed to the frontend as SAVE_RAM: the core kept it in
# a file of the system folder, which here lasts as long as the page.
sub('core/hw/maple/maple_devs.cpp', [
    ('struct maple_sega_vmu: maple_base\n{\n\tFILE *file = nullptr;\n\tu8 flash_data[128_KB];\n',
     '// Memory card A1, the save of the frontend (onoke): it outlives the device.\nu8 onoke_vmu_a1[128_KB];\n\n'
     'struct maple_sega_vmu: maple_base\n{\n\tFILE *file = nullptr;\n\tstatic constexpr size_t FLASH_SIZE = 128_KB;\n'
     '\tu8 own_flash[FLASH_SIZE];\n\tu8 *flash_data = own_flash;\n', 1),
    ('sizeof(flash_data)', 'FLASH_SIZE', 10),
    ('ser << flash_data;', 'ser.serialize(flash_data, FLASH_SIZE);', 1),
    ('deser >> flash_data;', 'deser.deserialize(flash_data, FLASH_SIZE);', 1),
    ('\t\tmemset(flash_data, 0, FLASH_SIZE);\n\t\tmemset(lcd_data, 0, sizeof(lcd_data));\n\n        // Load existing',
     '\t\tmemset(lcd_data, 0, sizeof(lcd_data));\n\t\tif (!strcmp(logical_port, "A1"))\n\t\t{\n\t\t\tflash_data = onoke_vmu_a1;\n'
     '\t\t\tbool empty = true;\n\t\t\tfor (size_t i = 0; i < FLASH_SIZE && empty; i++)\n\t\t\t\tempty = flash_data[i] == 0;\n'
     '\t\t\tif (empty)\n\t\t\t\tinitializeVmu();\n\t\t\tfullSaveNeeded = false;\n\t\t\treturn;\n\t\t}\n'
     '\t\tmemset(flash_data, 0, FLASH_SIZE);\n\n        // Load existing', 1),
])
sub(RETRO, [
    ('void *retro_get_memory_data(unsigned type)\n{\n',
     'extern u8 onoke_vmu_a1[128 * 1024];\n\nvoid *retro_get_memory_data(unsigned type)\n{\n'
     '   if (type == RETRO_MEMORY_SAVE_RAM && settings.platform.isConsole())\n      return onoke_vmu_a1;\n', 1),
    ('size_t retro_get_memory_size(unsigned type)\n{\n',
     'size_t retro_get_memory_size(unsigned type)\n{\n'
     '   if (type == RETRO_MEMORY_SAVE_RAM && settings.platform.isConsole())\n      return sizeof(onoke_vmu_a1);\n', 1),
])
# EmulatorJS leaves the BIOS next to the game, not in a dc/ folder of its own.
sub('shell/libretro/oslib.cpp', [
    ('std::string findFlash(const std::string& prefix, const std::string& names_ro)\n{\n   std::string root(game_dir_no_slash);\n',
     'static std::string findFlashIn(std::string root, const std::string& prefix, const std::string& names_ro)\n{\n', 1),
    ('std::string getFlashSavePath(',
     '// In dc/ or, as onoke has it, in the system folder itself.\n'
     'std::string findFlash(const std::string& prefix, const std::string& names_ro)\n{\n'
     '\tstd::string dir(game_dir_no_slash);\n\tstd::string path = findFlashIn(dir, prefix, names_ro);\n'
     '\tif (path.empty() && dir.size() > 3)\n\t\tpath = findFlashIn(dir.substr(0, dir.size() - 3), prefix, names_ro);\n'
     '\treturn path;\n}\n\nstd::string getFlashSavePath(', 1),
])

# C++ exceptions of WebAssembly itself (iOS 15.2). Through JavaScript, every try block that
# runs costs two trips out: half the time of a frame, as there is one around each JIT block.
sub('CMakeLists.txt', [
    ('\t\ttarget_compile_options(${PROJECT_NAME} PRIVATE -fexceptions)\n',
     '\t\t# onoke: exceptions of WebAssembly\n\t\ttarget_compile_options(${PROJECT_NAME} PRIVATE -fwasm-exceptions)\n', 1),
    ('\tset(CMAKE_POSITION_INDEPENDENT_CODE ON)\n',
     '\tif(NOT EMSCRIPTEN)\n\t\tset(CMAKE_POSITION_INDEPENDENT_CODE ON)\n\tendif()\n', 1),
])

s = open(f'{ROOT}/{RETRO}', newline='').read() + open(f'{ROOT}/{AUDIO}', newline='').read()
for word in ('XMLHttpRequest', 'hudlog', 'fly_worklet_push', 'fly_owed', 'fc-hud'):
    if word in s:
        raise SystemExit(f'still there: {word}')
print('clean')
