# PSP core (PPSSPP) with a WebAssembly JIT

Sources of `ejs-psx/cores/ppsspp-thread-wasm.data`. PPSSPP is GPL-2.0-or-later, and so are these changes to it.

- `ppsspp.patch`: every change to existing files over [EmulatorJS/ppsspp](https://github.com/EmulatorJS/ppsspp) `fa917eb`.
- `WasmJit.cpp`, `WasmJit.h`: the JIT, for `Core/MIPS/IR/`. `test.cpp` and `test-psp.sh` compare it with the interpreter.
- `retroarch.patch`: link options, and 12 threads created up front instead of 32.
- `split-video-psp.sh`: compiles the video and ATRAC3 decoders into many small functions. Once, after `build-psp.sh ffmpeg core` and before the release.
- `build-psp.sh`, `release-psp.sh`, `link-psp.sh`, `remove.txt`: the scripts, with the paths of the machine that builds it (`/opt/ejs-build-psp`).
- `meta/`: files EmulatorJS expects inside the `.data`.

## Memory (phones close the page over it)

- A video is decoded with one thread. ffmpeg made ten workers when the first one started.
- Safari optimizes a whole function at once, and the huge ones of the H.264 decoder took 250 MB for a moment, at the first video. Hence `split-video-psp.sh`: peak 820-830 MB before, 535-601 MB after (iOS simulator, God of War).
- Each thread created up front takes memory even if idle. God of War uses 7; the other 5 are for saving, the network and the like.
- Vulkan, glslang, SPIRV-Cross and the JIT for x86 are left out: 5 MB of code that could not run.
- A JIT region does not repeat the blocks of other regions, and past 6000 modules all are let go of. A limit under what a scene uses (about 2000 in a fight) makes it translate without end.
- Each thread has its own `wasmTable`: slots are only let go of from the emulator's thread.

Tried, with no gain that could be measured: `-Os` for the files that don't run every frame, and fewer JIT modules (with no JIT at all the cinematic took 13 MB less).

Two runs of the same core can differ by 130 MB: alternate the versions and repeat.

## Options left out of the menu

`ppsspp_backend` (Vulkan left a black screen), `ppsspp_software_rendering` (13 FPS), and the two that need Vulkan. Someone who had saved them starts as if they had not.

## Sound

The emulator's thread fills the output buffer while `retro_run()` sends it, so it goes under a lock. Without it pieces were lost and it crackled.

## Publishing

Keep a copy of the current files, replace `ppsspp-thread-wasm.data`, and only then write `reports/ppsspp.json` with a new `buildStart`: devices keep the core they have until it changes.
