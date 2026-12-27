# Game Boy Advance core (mGBA)

`package/` replaces the npm package `@thenick775/mgba-wasm` 2.7.1 (`package.json` points here). mGBA is MPL-2.0, and so are these changes to it.

- `mgba.patch`: every change over [thenick775/mgba](https://github.com/thenick775/mgba) `v2.7.1`.
- `build.sh <empty folder> [--install]`: downloads the sources, applies the patch and builds them. Needs emsdk 6.0.5.

After changing `package/`, run `bun install`: the web is built with the copy in `node_modules`.

## What the patch changes

Online link cable (`linkNet*` in `src/platform/wasm/main.c`). Each device runs both consoles and only the players' buttons travel, so both devices have to compute exactly the same:

- A console does not start a frame until the buttons of that frame are known.
- One thread runs both consoles, always in the same order. The local cable of the Advance (`linkLocal*`) still has a thread for each.
- The cartridges' clock starts at a time both devices agree on.
- Memory starts clean. In the web it could hold leftovers, and then the two devices parted ways within seconds.
- The other player's console is not drawn.

The web side is `src/features/emulator/linkSync.ts`: which frame each button belongs to, how much delay the connection needs, and the check below.

## Checking a change

Every 120 frames the core makes a hash of each console's memory and registers (`linkNetStatus().hashes`), and the devices compare them while playing: if they differ, a notice comes up and `[link] the consoles differ since frame N` is printed to the console. The same game as player 1 and as player 2, with the same buttons, must give the same hashes.

## Game Boy and Game Boy Color

mGBA has no cable for them in the web, so they have their own (`mEmscriptenGBLink` in `main.c`), the same for the local cable and online: one thread runs both consoles, and always the one that is behind, a scanline or so at a time (`GB_LINK_STEP`). When a game starts a transfer, the other console is taken to that very moment and the two bytes change places there. A finer step costs more and changes nothing: the exchange does not depend on it.

- Frames are counted by time and not by picture: a console that turns its screen off, as most do between scenes, makes no picture, and the two would part.
- The border of the Super Game Boy is off during the cable: it changes the size of the picture in the middle of a game.

Tried online with two devices, all with the same memory from start to end: Tetris, Dr. Mario, Tetris DX, and a whole trade between Pokémon Red and Blue. A game that has no cable just runs.
