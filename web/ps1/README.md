# PS1 core (Beetle PSX HW) with a WebAssembly JIT

Sources of `ejs-psx/cores/mednafen_psx_hw-wasm.data`. Beetle is GPL-2.0, and so are these changes to it.

- `beetle.patch`: every change over [EmulatorJS/beetle-psx-libretro](https://github.com/EmulatorJS/beetle-psx-libretro) `779b894`.
- `wasm_jit.cpp`, `wasm_jit.h`: the JIT. It turns the PlayStation code that runs most into WebAssembly, exact to the cycle. What it does not handle runs in the interpreter.
- `retroarch.patch`: heap size, link options and no slow motion notice (rooms slow a device down for a moment) over EmulatorJS/RetroArch `97f2cfa`. It also leaves RetroArch's own CHD reader out: it has the same function names as Beetle's but not the FLAC codec, the link kept that one, and no `.chd` disc started (`TOC first(99)/last(0) track numbers bad`).
- `build.sh <empty folder>`: downloads the sources, applies all this and builds. Needs emsdk 3.1.74.
- `meta/`: files EmulatorJS expects inside the `.data`.

## What the patch changes besides the JIT

- Discs are read in parts, not whole; the 448 MB PGXP table is taken only when used.
- Vertices and indices go to the GPU once per frame.
- VRAM pixels are put in WebGL's order when uploaded, so 2D pictures have the right colours (Crash `LOADING`).
- A game can use as a texture what it just drew, copies inside VRAM work, colours are truncated like on the console and the mask bit is kept (Metal Gear Solid under water).
- Lines are quads one PS1 pixel wide (Metal Gear Solid radar).
- The DualShock tells the page its vibration and its Analog light, and takes the page's Analog button (`ONOKE_dualShock`, `src/features/emulator/dualShock.ts`).

## Checking a change

The JIT must give the same as the interpreter: build with `WJ_FLAGS='-DWJ_TRACE'`, load a state with and without `globalThis.__nojit=1`, and compare the RAM of the states saved at the same frames. The only byte that may differ is `ReadAbsorbDummy`. For the picture, compare the same frames with `beetle_psx_hw_renderer=software`.

What matters is the energy used at normal speed, not the maximum speed.

The console must have no `[jit]` warning. Linked without `-s ALLOW_TABLE_GROWTH=1` the game runs the same, but all in the interpreter: `WebAssembly.Table.grow(): failed to grow table`.

## Publishing

Keep a copy of the current files, replace `mednafen_psx_hw-wasm.data`, and only then write `reports/mednafen_psx_hw.json` with a new `buildStart`: devices keep the core they have until it changes. The web does not use the threads variant for PS1.
