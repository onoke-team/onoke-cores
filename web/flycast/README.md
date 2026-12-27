# Dreamcast core (Flycast)

Sources of `ejs-psx/cores/flycast-wasm.data`. Flycast is GPL-2.0, and so are these changes to it.

- Base: [Flycast](https://github.com/flyinghead/flycast) `2c48c01` with [flycast-wasm](https://github.com/nasomers/flycast-wasm) `16e9c7b`, which adds an SH4 to WebAssembly JIT. Its patch needs `git apply --ignore-whitespace`.
- `patch-onoke.py <flycast>`: our changes to Flycast, each with its reason.
- `patch-retroarch.py <RetroArch>`: the sound output is kept open when the game changes between 50 and 60 Hz.
- `onoke_stubs.c`: what the port linked from an object file without sources.
- `dc-core.sh`, `dc-link.sh`: build and link, with emsdk 3.1.74. They expect `/opt/ejs-build-dc` on the build machine: `port/`, `source/` (Flycast patched) and `RetroArch/` (the tree of the PS1 core).

## What our changes do

- C++ exceptions are WebAssembly's own. Through JavaScript they took half the time of a frame.
- Memory card A1 is the game's save (`.srm`), like in any other console.
- The BIOS (`dc_boot.bin`, `dc_flash.bin`) is also looked for next to the game.
- Sound and pace go through RetroArch, and the port's timers and performance recorder are gone.

Code Veronica standing in the first cell, desktop Chrome: from 15.8 to 7.8 ms of processor per frame.

## Limits

- No Windows CE games: the JIT does not emulate the SH4's MMU.
- No online play: Onoke starts the core with DCNet disabled and hides the option.
