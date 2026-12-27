# onoke-cores

The libretro cores [Onoke](https://github.com/onoke-team/onoke-releases) downloads, and the
patches and build recipes they are built with — for both the **native** app (Switch,
Windows, macOS, Linux) and the **web** client (WebAssembly / Emscripten).

They do not travel inside the native app: most of them are GPL and the app is not. Each
core keeps its own licence, and this repo is what answers for the binaries — for every core
distributed, the upstream repository, exact commit, patches and build recipe are recorded
here.

## Native cores (`cores.lock.json`)

Every entry in `cores.lock.json` is built from source (`origin: "source"`). Cores suffixed
with `_online` are pinned to the exact commits and patches used by the web builds so native
and browser players can join the same online rooms without desyncs.

| core | systems | Switch | Windows | macOS | Linux |
|---|---|:--:|:--:|:--:|:--:|
| Azahar | Nintendo 3DS |  | yes | yes | yes |
| Beetle PSX HW (`mednafen_psx_hw`) | PlayStation |  | yes | yes | yes |
| Beetle PSX HW Online (`mednafen_psx_hw_online`) | PlayStation (online rooms) |  | yes | yes | yes |
| Citra | Nintendo 3DS | untested |  |  |  |
| DOSBox Pure | DOS | yes | yes | yes | yes |
| FinalBurn Neo | Arcade, Neo Geo, CPS1/2/3 | yes | yes | yes | yes |
| FinalBurn Neo Online (`fbneo_online`) | Arcade, Neo Geo, CPS1/2/3 (online) | yes | yes | yes | yes |
| FCEUmm | NES, Famicom | yes | yes | yes | yes |
| FCEUmm Online (`fceumm_online`) | NES, Famicom (online) | untested | untested | yes | yes |
| Flycast | Dreamcast, Naomi, Atomiswave | yes | yes | yes | yes |
| Gambatte | Game Boy, Game Boy Color | yes | yes | yes | yes |
| Genesis Plus GX | Mega Drive, Sega CD, Master System, Game Gear, SG-1000 | yes | yes | yes | yes |
| Genesis Plus GX Online (`genesis_plus_gx_online`) | Mega Drive, Sega CD, Master System (online) | yes | yes | yes | yes |
| melonDS | Nintendo DS | yes | yes | yes | yes |
| melonDS Online (`melonds_online` + `ds_alone`) | Nintendo DS (2–8P wireless + WFC) |  | yes | yes | yes |
| mGBA | GBA, Game Boy, Game Boy Color | yes | yes | yes | yes |
| mGBA Online (`mgba_online`) | GBA, Game Boy, Game Boy Color (Cable Link) | yes | yes | yes | yes |
| Mupen64Plus-Next | Nintendo 64 | yes | yes | yes | yes |
| Mupen64Plus-Next Online (`mupen64plus_next_online`) | Nintendo 64 (online) | untested | untested | yes | yes |
| PCSX ReARMed | PlayStation | yes | yes | yes | yes |
| PPSSPP | PlayStation Portable | untested | yes | yes | yes |
| Snes9x | Super Nintendo | yes | yes | yes | yes |
| Snes9x Online (`snes9x_online`) | Super Nintendo (online) | yes | yes | yes | yes |
| VBA Next | Game Boy Advance | yes | yes | yes | yes |

## Web cores (`web/`)

The `web/` directory holds the matching Emscripten / WebAssembly patches, C/C++ shims,
metadata and build scripts used by the browser client (without compiled `.wasm`/`.data`
artifacts):

| folder | cores / systems |
|---|---|
| `web/arcade/` | FinalBurn Neo (Neo Geo), MAME 2003 / 2003-Plus, FBAlpha 2012 CPS2 |
| `web/consoles/` | FCEUmm (NES), Snes9x (SNES), Genesis Plus GX (Mega Drive / SMS) |
| `web/flycast/` | Flycast (Dreamcast, SH4-to-WASM JIT) |
| `web/melonds/` | melonDS + `ds-alone` (Nintendo DS wireless + Slot 2) |
| `web/mgba/` | mGBA (GB / GBC / GBA Cable Link) |
| `web/n64/` | Mupen64Plus-Next (N64 + WASM JIT) |
| `web/ppsspp/` | PPSSPP (PSP + WASM JIT) |
| `web/ps1/` | Beetle PSX HW (PlayStation + WASM JIT + DualShock hook) |

## Releases

| tag | what it carries |
|---|---|
| `cores-switch`  | Switch `.so` files, `cores-switch.json`, `cores.lock.json`, `patches.tar.gz` |
| `cores-windows` | Windows `.dll` files, `cores-windows.json`, `cores.lock.json`, `patches.tar.gz` |
| `cores-macos`   | macOS `.dylib` files, `cores-macos.json`, `cores.lock.json`, `patches.tar.gz` |
| `cores-linux`   | Linux `.so` files, `cores-linux.json`, `cores.lock.json`, `patches.tar.gz` |

They are moving tags: they always point at the latest build, because the app asks for a
fixed URL. The app reads its platform's manifest, checks the sha256 of every core (and any
companion binary such as `ds_alone`) before installing it.

## What is in here

- **one folder per native core** -- patches applied on top of upstream (Switch aarch64
  porting, JIT W^X, shared OpenGL context fixes, online room / WFC / Cable Link shims).
- **`build-scripts/`** -- Switch relink Makefiles (`*-switch-so.mk`) and shell helpers
  (`build-gba.sh`, `build-psp.sh`).
- **`cores.lock.json`** -- exact upstream repository, commit, patches, recipe and output
  binary for every native core on Switch, Windows, macOS and Linux.
- **`web/`** -- Emscripten/WASM patches, JIT/netplay glue and build scripts for the web
  client.

## Building one yourself

Everything needed for a native core is in `cores.lock.json`, per core and per platform:

```sh
git clone <repo> <dir>              # the "repo" field
cd <dir> && git checkout <commit>   # "commit": exact base commit for the patches
git apply /path/to/onoke-cores/<core>/*.patch
<recipe>                            # the "recipe" field, run from that directory
```

For web cores, see the `README.md` and `build.sh` inside each `web/<system>/` directory.

## Licences

Each core is its upstream's work and keeps its licence — most are GPLv2 or GPLv3. Nothing
here is part of Onoke, and Onoke's own licence does not extend to any of it. The patches in
this repo are offered under the licence of the project each one patches.
