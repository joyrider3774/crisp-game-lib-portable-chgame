# crisp-game-lib-portable for CHGame

The [crisp-game-lib](https://github.com/abagames/crisp-game-lib) games by
ABA Games, through [crisp-game-lib-portable](https://github.com/abagames/crisp-game-lib-portable),
on the [CHGame](https://github.com/bateske/CHGame) handheld: a 48 MHz RISC-V
(CH32X035) with 50 KB of flash and 18 KB of RAM for a sketch, a 128x128
screen, eight buttons and a buzzer.

<p align="center">
<img src="docs/game-gravitywell.png" width="256" alt="Gravity Well on the CHGame">
<img src="docs/cart.png" width="256" alt="The Crisp Game Lib cart's cover in the CHGame's visual menu">
<img src="docs/game-hexmin.png" width="256" alt="Hexmin on the CHGame">
</p>

<p align="center">
<img src="docs/game-antlion.png" width="256" alt="Ant Lion on the CHGame">
<img src="docs/game-bblast.png" width="256" alt="B Blast on the CHGame">
<img src="docs/game-rwheel.png" width="256" alt="R Wheel on the CHGame">
</p>
<p align="center"><sub>The cart's cover in the CHGame's visual menu, between Gravity Well and Hexmin, and Ant Lion, B Blast and R Wheel: running on the CHGame (in the CHGame emulator).</sub></p>

The games come from the SDL port (crisp-game-lib-portable-sdl), unchanged:
192 of its 266 fit the CHGame. [excluded_games.txt](excluded_games.txt) says
why the others do not: not enough RAM, too many hit boxes, or a view that would
have to be drawn smaller than 73% of its size (the 6x6 characters lose too
many pixels below that). Each game is its own binary, and one `.chgame` cart
holds them all: the
CHGame's SD game menu lists them in a folder per letter (A, B, C ...), each
with its cover, and installs the one you pick. Every game also comes on a
cart of its own.

## Playing

| Button | |
|---|---|
| D-pad, A, B | as in the game (most games: any button) |
| SELECT | sound on/off (remembered) |
| START | back to the SD game menu |

Games that use the mouse show a cursor that the D-pad moves. Each game keeps
its hi-score in flash.

### Play it in your browser

**[Play the cart in the CHGame web emulator](https://play.chgame.website/CHGame_Emulator.html?rom=https%3A%2F%2Fraw.githubusercontent.com%2Fjoyrider3774%2Fcrisp-game-lib-portable-chgame%2Fmaster%2Fcart%2Fcrisp-games.chgame&board=rev0)**:
the cart with every game ([cart/crisp-games.chgame](cart/crisp-games.chgame)),
in the CHGame's own menu.

To embed it in a web page (a forum post, for example; GitHub does not show
iframes):

```html
<iframe src="https://play.chgame.website/CHGame_Emulator.html?embed=1&amp;view=compact&amp;rom=https%3A%2F%2Fraw.githubusercontent.com%2Fjoyrider3774%2Fcrisp-game-lib-portable-chgame%2Fmaster%2Fcart%2Fcrisp-games.chgame&amp;board=rev0" title="CHGame player" width="560" height="760" style="max-width:100%;border:0" allow="fullscreen; gamepad; autoplay" allowfullscreen></iframe>
```

The emulator loads the cart from `raw.githubusercontent.com`, which lets other
sites fetch it; a release download (`github.com/.../releases/download/...`)
does not, so the emulator cannot load one ("Failed to fetch").

## Downloads

The [releases](https://github.com/joyrider3774/crisp-game-lib-portable-chgame/releases)
have `crisp-games.chgame` and a zip with it, every game's own cart
(`carts/`) and an SD card's files for each board (`sdcard-rev0/`,
`sdcard-rev1/`, with a README on adding them to a card).

## Building

Needs the CHGame board package (0.4.1 or later) and `arduino-cli` (the one
inside Arduino IDE 2 is found by itself), and Python 3.

```
python tools/build_all.py                       # every game, rev0 + rev1, carts
python tools/build_all.py --games PinClimb --boards rev1
```

builds in parallel (`--jobs`, default: one per CPU; each worker keeps its
own sketch and build folder, so the core and libraries are compiled once per
worker) and writes to `out/`:

| | |
|---|---|
| `crisp-games.chgame` | the cart with every game that built |
| `carts/<id>.chgame` | each game on a cart of its own |
| `crisp-game-lib-chgame.zip` | the release, one zip with no zips inside: `crisp-games.chgame` at its root, each game's cart in `carts/`, and an SD card's files per board in `sdcard-rev0/` and `sdcard-rev1/` (the games in a CRISP GAME LIB menu folder with a folder per letter inside; its `README.txt` says how to add them to a card that already has games) |
| `bin/<board>/<id>.bin` | the binaries |
| `report.csv` | flash, RAM and RAM tier of every build, and why any failed |
| `logs/<board>/<id>.txt` | each build's output |
| `covers/` | the folder and cart covers |

Each game's cart carries its controls and description (from the game's own
`[Tap] ...` lines), its source link and a picture for the visual menu. The
pictures are kept in [screenshots/](screenshots/), so a build (CI) needs
nothing outside this repository for them. A game without one gets one made:
another port's screenshot when there is one beside this repository
(crisp-game-lib-portable-sdl-with-duktape, -sdl, -funkey), converted to how
the CHGame shows the game, or else rendered by playing the game on the PC
with this port's own library (`tools/shot/shot_host.c`, needs gcc).
`--refresh-shots` makes them all again, `--shots rendered` only renders.

Options: `--games`, `--boards`, `--jobs`, `--no-build` (carts from an
earlier run's binaries), `--no-shots`, `--no-cart`, `--no-package`, `--cli`,
`--gcc`.

The zip's SD card files are made by chcart, the CHGame tools that write a
card's menu index, CHG files and pictures. It comes from a checkout of
[bateske/CHGame](https://github.com/bateske/CHGame): `--chgame-tools` (or
`$CHGAME_TOOLS`) names its `tools/` folder, by default `../CHGame/tools`.
Without one the zip is left out and the carts are still made.

What the build needs besides the toolchain is kept in the repository:
[screenshots/](screenshots/), `hitbox_peaks.json` (the most hit boxes each
game was measured to use), `build_plans.json` (the RAM plan each game builds
with, so there are no trial builds; `--fresh` ignores it) and
[excluded_games.txt](excluded_games.txt) (the games that do not fit, with why;
`--include-excluded` tries them anyway), `game_opts.json` (the games built
with `-O2` instead of `-Os`, where that fits and was measured faster: `--opt O2
--out DIR` builds that experiment beside the real build), and
`stack_peaks.json` (each game's
stack, measured in the CHGame emulator when it is beside this repository:
`../chgame_emulator/build/chg_headless`). The original games' links come from
[data/ported_games.csv](data/ported_games.csv).

### CI

[.github/workflows/build-releases.yml](.github/workflows/build-releases.yml)
is run by hand (Actions > Build releases > Run workflow). It installs
arduino-cli and the CHGame board package (pinned versions), builds every game
for both boards, fetches chcart from bateske/CHGame (`tools/`, `spec/` and
`platform/bootloader/src/` at a pinned commit) and uploads the zip and the
report as an artifact. Give it a version (for example `v1.0`) and it also
makes a GitHub release tagged with that version, with
`crisp-game-lib-chgame-<version>.zip` as its download; leave the version
empty to only build.

Put a cart on the card with the CHGame tools: `chgame cart deploy
out/crisp-games.chgame --card E:\`.

To work on one game in the Arduino IDE: copy it from `games/` into
`cglpchgame/src/` (only one game there at a time), set its add function in
`cglpchgame/src/gameSelect.h` (and any smaller limits a game needs in
`buildConfig.h`), and add to the build flags
`-fsingle-precision-constant` (C) and `-DGFX_W=104 -DGFX_H=104
-DGFX_CHUNK_ROWS=1` for a 100x100 game (the IDE cannot set these; `tools/build_all.py` does).

## How it fits

- **One game per binary.** A crisp game, the library and the CHGame core come
  to 33-44 KB of flash.
- **RAM.** The framebuffer is sized to the game's view and shown in the
  middle of the panel (104x104, 5.4 KB, for a 100x100 game instead of 8 KB for
  the whole screen). The library's tables are cut down: 256 compact hit boxes
  instead of 2048 and no spatial grid, a 40-entry character cache that recycles
  entries, the font packed to bits, the replay kept as runs of inputs, the
  sound effects as buzzer step tables. A game whose own data leaves too little
  room is built again with smaller limits (`RAM_TIERS` in
  `tools/build_all.py`, written to the build's `buildConfig.h`; the tier is
  in the report).
- **Floats.** The chip has no FPU. `cglp.h` sends `sin()`, `sqrt()` ... to
  their float versions and the build makes literals floats, so the games
  (all but the few that declare doubles themselves) leave double-precision
  maths out (`-DCGLP_DOUBLE_MATH` turns this off for a game that needs it).
- **Speed.** crisp games are paced per frame, so they must keep up with
  60 fps. The chip has no FPU and its flash has 3 wait states, so the hot
  code runs from SRAM: our own soft float (`cglpFloat.c`: add, multiply,
  compare, conversions; bit-exact IEEE, checked by `tools/floattest/`),
  `floorf()` and an integer floor, the collision scan, and the character
  drawing. `sinf()`/`cosf()` are fixed point (0.52 ulp). Coordinates go to
  pixels in fixed point, characters straight into the framebuffer, and the
  build leaves out `-msave-restore`. Games that draw hundreds of hit boxes a
  frame get a collision grid (`CGLP_HIT_GRID`, same results).
  `tools/fps_check.py` measures every game in the CHGame emulator.
- **Stack.** The board reserves 2 KB; a game that needs more uses the free
  RAM below it. Every build marks its free RAM at power-on and the build
  plays it in the emulator to see how deep the stack went
  (`stack_peaks.json`); a RAM plan must leave room for it.
- **Sound.** The effects and background music are made as in the original and
  played on the buzzer by the CHGame library's audio engine.
- **Saving.** The hi-score and the sound switch go in the CHGame save pages,
  under a magic of the game's own ("cg" and a number from its id).

## Credits

- **ABA Games**: the games and crisp-game-lib.
  - [crisp-game-lib-games](https://github.com/abagames/crisp-game-lib-games), the original games (JavaScript), playable at [abagames.github.io/crisp-game-lib-games](https://abagames.github.io/crisp-game-lib-games/)
  - [crisp-game-lib](https://github.com/abagames/crisp-game-lib), the JavaScript library
  - [crisp-game-lib-portable](https://github.com/abagames/crisp-game-lib-portable), the C version of the library and its first games
- **joyrider3774**: the C ports of the games and this port.
  - [crisp-game-lib-portable-sdl](https://github.com/joyrider3774/crisp-game-lib-portable-sdl), where the 266 games in `games/` come from (many of them ported to C with the help of Claude AI)
  - [crisp-game-lib-portable-chgame](https://github.com/joyrider3774/crisp-game-lib-portable-chgame), this repository: the CHGame platform layer, the cut-down library and the cart builder
- **bateske**: the [CHGame](https://github.com/bateske/CHGame) handheld, its board package, the CHGame library (Apache-2.0; its 3x5 font is Press Play On Tape's) and CHGfx (MIT), which every binary is built with.
- **Claude** (Anthropic) assisted with this port.

## Licences

- This repository (the CHGame port, its library changes and tools): MIT, joyrider3774 ([LICENSE](LICENSE)).
- The games and crisp-game-lib-portable: MIT, ABA Games ([LICENSE_abagames.txt](LICENSE_abagames.txt), [LICENSE_sdl_port.txt](LICENSE_sdl_port.txt)).
- The CHGame library: Apache-2.0 ([licenses/CHGame-library-LICENSE.txt](licenses/CHGame-library-LICENSE.txt), [NOTICE](licenses/CHGame-library-NOTICE.txt)). CHGfx: MIT, its font data as it says ([licenses/CHGfx-LICENSE.txt](licenses/CHGfx-LICENSE.txt), [licenses/CHGfx-LICENSE.Apache-2.0.txt](licenses/CHGfx-LICENSE.Apache-2.0.txt)).

Every game's cart carries all of these with its binaries.
