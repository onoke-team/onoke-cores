# Nintendo DS core (melonDS)

Sources of `ejs-psx/cores/melonds-wasm.data` and `melonds-thread-wasm.data`. melonDS is GPL-3.0, and so are these changes to it.

- `melonds.patch`: every change over [EmulatorJS/melonDS](https://github.com/EmulatorJS/melonDS) `18a057d`.
- `ARMInterpreter9.cpp`, `ARMInterpreter7.cpp`: the interpreter compiled once for each processor.
- `retroarch.patch`: heap size, and no notices about slow motion, over EmulatorJS/RetroArch `97f2cfa`.
- `build.sh <empty folder>`: downloads the sources, applies all this and builds both variants and `ds-alone`. Needs emsdk 3.1.74.
- `package/`: `ds-alone`, the console without a screen, which the web takes in as a module.
- `meta/`: files EmulatorJS expects inside the `.data`.

## What the patch changes

- The OpenGL renderer works in WebGL2 (up to 8x resolution).
- Cartridges are read in parts, not whole.
- 2D layers, sprites and colour effects are drawn 4 or 8 pixels at a time (SIMD). Same pixels as before, and only with the OpenGL renderer.
- Each processor has its own copy of the interpreter, so its calls are direct, and reads main RAM without going through the bus functions.

Together, 26 to 45 % less energy in the game's process at normal speed. What is left is spread out: a JIT would save perhaps 10 to 20 % more.

- A console that starts without system files has its wireless data and Nintendo's logo where the real BIOS keeps it, taken from the game's own header. Without the first, Pokémon Diamond did not get past its menu once there was a saved game; without the second no game sees a GBA cartridge.

## Rooms

Each device runs every console of the room, frame by frame, and only the buttons travel (`src/features/emulator/dsLink.ts` and `dsConsoles.ts`). The player's own console is the core on screen; each of the others is a `ds-alone`, with its game read from the cartridge installed on this device or from RomM. What a console says over the air is handed to the others with the time it was said, so a delay in the network never reaches the games: they only wait for the buttons.

- `src/libretro/onoke_room.cpp`: turns a console on in a room, always in the same state whatever it was doing before, runs its frames, takes out and puts in what it says, and gives a hash of it to check that all the devices have the same.
- `src/Wifi.cpp`: the wireless of newer versions of melonDS, over this one.
- `src/libretro/onoke_alone.cpp`: what `ds-alone` has instead of RetroArch.
- `onoke_room_draw`: a device that falls behind runs every frame, but does not draw them all.

In a room the clock, the address and the settings of each console are those of the room, and the second slot is empty.

## A GBA cartridge in the second slot

`src/libretro/onoke_slot2.cpp`, used from `src/features/emulator/dsSlot2.ts`. The page puts the game and its save in the core's memory and turns the console off and on, since games look at the slot when they start. `onoke_slot2_changes` counts the writes to its save, and `onoke_slot2_quiet` tells for how many frames neither that save nor the DS game's own has changed: only then are both kept, the DS one first. States have nothing of the cartridge.

## Checking a change

- A room must not depend on what each device had running: turn on the same two consoles in a new module and in one that has played something else, give them the same buttons, and compare `onoke_room_hash` every 120 frames.

- `CXXFLAGS=-DDS2D_VERIFY`: draws every 2D line with the plain code and with the SIMD one and prints the differences to the console. There must be none.
- `CXXFLAGS=-DDS_VERIFY`: stops the clock and prints a hash of the console's memory and registers every 60 frames. Two builds that load the same state must print the same. Starting from power on is not always repeatable, not even with the same build.

What matters is the energy used at normal speed, not the maximum speed.

## Publishing

Keep a copy of the current files, replace both `.data`, and only then write `reports/melonds.json` with a new `buildStart`: devices keep the core they have until it changes. The web does not use the threads variant for DS.
