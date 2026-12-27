# Nintendo 64 core (Mupen64Plus-Next) with a WebAssembly JIT

Sources of `ejs-psx/cores/mupen64plus_next-wasm.data`. Mupen64Plus-Next is GPL-2.0, and so are these changes to it.

- `core.patch`: every change over [EmulatorJS/mupen64plus-libretro-nx](https://github.com/EmulatorJS/mupen64plus-libretro-nx) `4a3925d`.
- `wasm_jit.cpp`, `wasm_jit.h`: the JIT. They go in `mupen64plus-core/src/device/r4300/`.
- `retroarch.patch`: over EmulatorJS/RetroArch `97f2cfa`.
- `meta/`: files EmulatorJS expects inside the `.data`.

Built with emsdk 3.1.74: `emmake make platform=emscripten` in the core, its `.bc` copied to RetroArch's `emulatorjs/`, and `EXTRA_LD="-s ALLOW_TABLE_GROWTH=1" emmake ./build-emulatorjs.sh` there; `meta/` is added to the `.data` with 7z. There is no script here that does it from nothing yet.

## What the patch changes besides the JIT

- The cartridge is read once, straight into place, and the heap is smaller.
- `libretro-common/glsm/glsm.c`: what each GL program was last given was kept in a table for 1024 programs. On the web all GL objects share one counter, so a program made later wrote past the end, over the cartridge in memory: Mario Kart 64 froze at the start of a race. The table now grows.
- `GLideN64/src/GBI.cpp`: Mario Kart 64 draws with another graphics program (`F3DLX 0.95`) when there are two players or more, and it was not known as one of the old ones: every texture rectangle showed only the first pixel of its texture, so the item, the time and the lap were missing. The line is the one of the original GLideN64 (`5256259`, February 2025).
- Settings by game that GLideN64 and mupen64plus-core have and this core lacked, below, and `webRead`, which is ours.
- Online mode (`n64_net_*` in `libretro/libretro.c`), below. It does nothing until it is turned on.

## Settings by game

The core compiles its tables from `custom/GLideN64/GLideN64.custom.ini.h` and `custom/mupen64plus-core/main/mupen64plus.ini.h`; the `.ini` files next to them are not read. Compared with upstream in December 2026 and tried one by one:

| Game | Change | What it fixes |
|---|---|---|
| Quest 64 | `enableHalosRemoval=1` | The text was pink. |
| Wipeout 64 | `CountPerOp=1` removed | In the pause menu a press counted more than once: going on with the race or down one line failed 24 times out of 24. It also uses less CPU. |
| Banjo-Kazooie | `copyToRDRAM=1`, `webRead=1` | The puzzle pieces between scenes were black. |
| Majora's Mask | `copyAuxToRDRAM=1`, `webRead=2`, `enableLegacyBlending=0` | A picture taken with the Pictograph Box took about 9 seconds and came out wrong. |

Pokémon Stadium 1 and 2 are left without upstream's `SiDmaDuration=8192` and `CountPerOp=1`: they are only for the GB Tower, which needs a Transfer Pak, and the web has none.

`webRead` is there because WebGL cannot map a buffer to read it (`glMapBufferRange` gives 0): on the web the picture has never reached the console's memory, and `copyToRDRAM` and `copyAuxToRDRAM` do nothing by themselves. With `webRead` it is read with `glReadPixels`, which waits for the graphics card, so it goes only in the games that show a difference:

- `1`: every finished picture, and the auxiliary buffers.
- `2`: only the auxiliary buffers. It costs nothing until the game uses one.

Paper Mario, Pokémon Snap, Jet Force Gemini, Castlevania: Legacy of Darkness, Space Station Silicon Valley and Wave Race 64 have copy lines too, and no `webRead`: their first minutes look the same with it. The photos of Pokémon Snap were not tried.

## Online mode

Each device runs the game and only the players' buttons travel, so all of them have to compute exactly the same:

- The console does not start a frame until everybody's buttons for it are known.
- What the graphics card draws is never written back to the console's memory: it depends on the device and its resolution.

The web side is `src/features/emulator/ownGame.ts` and `linkSync.ts`.

## Checking a change

Every 120 frames the core makes a hash of the console's memory (`_n64_net_marked`, `_n64_net_hash`). The same state with the same buttons must give the same hashes on two browsers, at different resolutions, and on Safari against Chrome. Check too that the game is alive: two frozen games also match. If a new build runs the console differently from the one before, raise `VERSION` in `ownGame.ts`.

Never use EmulatorJS's `EmulatorJSGetMemoryData` to read memory: it frees an address of the stack. Use `_get_memory_data`.

## Publishing

Keep a copy of the current files, replace `mupen64plus_next-wasm.data`, and only then write `reports/mupen64plus_next.json` with a new `buildStart`: devices keep the core they have until it changes. Core first, web after.
