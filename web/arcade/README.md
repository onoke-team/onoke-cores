# Arcade cores (MAME 2003, MAME 2003-Plus, FB Alpha 2012 CPS2 and FinalBurn Neo for Neo Geo)

Sources of five files of `ejs-psx/cores/`. All have licences without commercial use, in `meta/`.

| Core | Source | What our patch changes, besides the rooms |
| --- | --- | --- |
| `mame2003_plus` | [EmulatorJS/mame2003-plus-libretro](https://github.com/EmulatorJS/mame2003-plus-libretro) `3a72dae`, the one of EmulatorJS 4.2.3 | The state of Double Dragon II and I, Robot was not whole: the first loaded a game with the wrong memory bank, the second hung |
| `mame2003` | [mame2003-libretro](https://github.com/libretro/mame2003-libretro) `6db8b53` | |
| `mame2003_plus_new` | [mame2003-plus-libretro](https://github.com/libretro/mame2003-plus-libretro) `b713018` | `path_get_mtime`, which EmulatorJS's RetroArch lacks: every game crashed on start. `mk3` gets its settings memory, taken from the game after a reset; without it the game stops at "errors detected" |
| `fbalpha2012_cps2` | [EmulatorJS/fbalpha2012_cps2](https://github.com/EmulatorJS/fbalpha2012_cps2) `3fb5b89` | |
| `fbneo_neogeo` | [EmulatorJS/FBNeo](https://github.com/EmulatorJS/FBNeo) `dedd04f` with `SUBSET=neogeo` | Neo Geo alone: 3.4 MB to download instead of 8.3 |

- `<core>.patch`: over the commit of the table. `retroarch.patch`: heap size and no slow motion notice, over EmulatorJS/RetroArch `97f2cfa`.
- `onoke_net.c`, `onoke_net.h`, `start.c`, `end.c`, `repes.py`: the rooms, below.
- `build.sh <empty folder> [core...]`: downloads the sources, applies all this and builds them. Needs emsdk 3.1.74.
- `meta/`: files EmulatorJS expects inside each `.data`.

Which game goes to which core, one by one, is in `src/features/emulator/coreMapping.ts`; where the buttons go, in `arcadePad.ts`.

## Rooms where each device runs the game

Only the buttons travel, so all the devices must do exactly the same from the same state. Loading a state is not enough: most drivers keep things in variables that are not in it and that a reset does not touch. In a sample of 24 games only 5 stayed equal.

`onoke_net_load(state, size, room)` closes the game, gives every variable of the core the value it had before opening it, opens it again and puts the state in. It takes about 0.1 s (0.7 s in Neo Geo games with an encrypted cartridge) and goes between two frames: RetroArch does not notice. For that:

- The core is linked in one piece between `start.c` and `end.c`, so its variables are in one stretch of memory with none of RetroArch's. `repes.py` takes out the files that RetroArch brings as well.
- `onoke_net.h` goes in front of every file: memory comes zeroed, random numbers always start the same, and in a room the clock starts in 2003 and runs with the frames.
- In a room the game does not read the scores and settings of whoever's device it is, and does not write there. MAME's factory memories (`bootstrap`) are given without a file.
- `onoke_net_end()` when the room ends: whoever goes on alone keeps the scores from there on.

To check a new version: the same state on two consoles with a different past, the same random buttons on both, and compare the state every 120 frames. Do it with the whole library, not with a sample: what fails is each game's own. And restart one game 60 times in a row: the memory in use must not grow.

## Why not EmulatorJS's own

- Its `mame2003` crashes on every game ("memory access out of bounds").
- Its `mame2003_plus` (June 2025) cannot save the state of 17 games, among them Mortal Kombat and NBA Jam: those drivers were marked as unable to. The newer source can, but it asks for newer files and turns down 13 of our games (tekken, vf, volfied, superman...). So the older source stays for most games and the newer one, under a name of its own, plays only those 17 and Pole Position.
- None of its cores can start the game from nothing, which the rooms need.
- The EmulatorJS of the CDN cannot send the picture to another player, so nothing arcade is taken from there. `saveFromOlderCore` in `arcadePad.ts` was for its files, which hand over the saved state by another function: it stays for devices that still have them.

## Checking a link

`grep "undefined symbol"` in the output of `build-emulatorjs.sh`. The `chdstream_*` ones are always there. Any other one is a function that RetroArch lacks, and the core crashes when it gets to it.

## Publishing

Keep a copy of the current files, replace the `.data`, and only then write `reports/<core>.json` with a new `buildStart`: devices keep the core they have until it changes. The files go before the web that asks for them. There is only the WebGL 2 version, so the web must not ask for the "legacy" one.
