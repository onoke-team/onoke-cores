# SNES, NES and Mega Drive cores (Snes9x, FCEUmm and Genesis Plus GX)

`package/` holds the cores that `NostalgistView.tsx` starts, with RetroArch inside each. They go with the web: Vite puts them in `dist/assets/`, and the service worker keeps each one the first time it is played. A page left open through a deploy that changed a core asks for a file that is gone: it reloads once and goes on (`reloadForNewVersion`).

| Core | Source | Licence |
| --- | --- | --- |
| `snes9x` | [libretro/snes9x](https://github.com/libretro/snes9x) `5a40cd5` | Snes9x's, no commercial use |
| `fceumm` | [libretro/libretro-fceumm](https://github.com/libretro/libretro-fceumm) `5cd4a43` | GPL-2.0 |
| `genesis_plus_gx` | [libretro/Genesis-Plus-GX](https://github.com/libretro/Genesis-Plus-GX) `eca60ff` | Its own, no commercial use |

RetroArch (GPL-3.0) is [libretro/RetroArch](https://github.com/libretro/RetroArch) `69a4f0e`.

- `build.sh <empty folder> [core...]`: downloads the sources, applies all this and builds them. Needs emsdk 3.1.74. What it leaves in `<folder>/out` goes in `package/`.
- `retroarch.patch`: what the rooms need of RetroArch.
- `onoke_net.c`, `onoke_net.h`, `start.c`, `end.c`, `repes.py`: the rooms, below.
- `players.c`: the adapter of each console for more than two players.

They are the ones that Nostalgist took from jsDelivr, plus the rooms: they spend the same CPU and open the states saved with those.

## Rooms where each device runs the game

As in the arcade cores (`cores/arcade/README.md`): only the buttons travel, so all the devices must do exactly the same from the same state, and a state does not hold everything a core has in its memory. `onoke_net_load(state, size, save, save_size)` closes the game, leaves the core's memory as it was before opening it, opens it again and puts in the state and the cartridge's battery memory. It takes 5 to 25 ms.

- `start.c` and `end.c` go at both ends of the core, so that its variables are in one stretch of memory with none of RetroArch's.
- `onoke_net.h` goes in front of every file of the core and gives its own `malloc`: memory comes zeroed, and what the game asked for is freed when starting again. What the core asks for before `retro_init` (the fixed objects of C++ in Snes9x) is never freed, and goes back to what it held.
- RetroArch does not start a frame until `onoke_net_ready()`: everybody's buttons are here.
- The battery's memory goes apart from the state. Genesis Plus GX does not keep it in the state, and says it has a size before running and another one later.

## Checking a change

- **After touching `onoke_net.h`, build from an empty folder.** `make` does not see that it changed, and with half of the files on the old one the core hangs after some restarts.
- The same state on two consoles with a different past, the same random buttons on both, and the hash of every 120 frames has to be the same.
- Start one game again 60 times in a row: the memory in use must not grow.
- A cartridge without a battery (`onoke_net_save_size()` is 0) never writes its save file: nobody must wait for it. Nostalgist's `saveSRAM()` waits a minute, and with it joining a room from the menu looked hung.
