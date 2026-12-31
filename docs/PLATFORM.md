# The platform layer

`ffx` is the game's own code with the PS2 around it replaced by `port/platform` and `port/libm`. It runs the game's `main`
(`Sg_Main`) and its main loop. A window uses SDL 3 for graphics, input and sound. Headless runs can also render and record sound.

## Running it

    build/ffx --disc PATH --pad SCRIPT --clock 20260101120000 --vsyncs 6000

| Option | Variable | Meaning |
|---|---|---|
| `--disc PATH` | `FFX_DISC` | disc image, or a folder that contains one |
| `--exe PATH` | `FFX_EXE` | the executable `SCES_504.90`, if it is not to come from the disc |
| `--card PATH` | `FFX_CARD` | folder that serves as the memory card in slot 1; without it there is no card |
| `--pad PATH` | `FFX_PAD` | script with button presses; without it nothing is pressed |
| `--clock TIME` | | fixed date and time. The game seeds its random numbers from the clock |
| `--frames N`, `--vsyncs N` | | stop after so many swaps of the display buffer, or vertical blanks |
| `--window`, `--fullscreen` | | open a window or use the whole screen (SDL 3) |
| `--fast` | | skip the 50 Hz wait in a window |
| `--aspect SHAPE` | `FFX_ASPECT` | 4:3, 16:10, 16:9, 21:9 or auto (matches window ratio), see [wide screens](RENDERER.md#wide-screens) (default 4:3) |
| `--wide-hud-edge` | | pin the corner field minimap to the widescreen edge instead of the 4:3 safe area (default off) |
| `--scale N` | `FFX_SCALE` | [internal resolution](RENDERER.md#internal-resolution) of the GPU renderer, 1 to 5 times the original (default 1) |
| `--menu N KEYS` | | with a window: open the [Escape menu](#escape-menu) at vertical blank N and press these keys |
| | `FFX_CONFIG` | the settings file, also for runs that otherwise use none |
| `--renderer gs\|soft\|null` | `FFX_RENDERER` | GPU (SDL 3), software or no picture. Default `gs` in a window, `null` otherwise |
| `--render-from N` | | start drawing at vertical blank N |
| `--screenshot N PATH`, `--screenshots N DIR` | | save one PNG or one every N vertical blanks. Select a renderer first |
| `--sparse` | | draw only near screenshots. Effects using earlier frames may differ |
| `--vu1 blocks\|steps\|check` | | run blocks, run individual instructions or compare both |
| `--trace-gs N PATH` | | trace drawing for two vertical blanks starting at N |
| `--sound iop\|null` | `FFX_SOUND` | disc driver or silence. Default `iop` with a window or wave file, otherwise `null` |
| `--wav PATH` | | write stereo PCM at 48 kHz. See [SOUND.md](SOUND.md) |
| `--trace-sound N` | | log driver calls and status changes starting at vertical blank N |
| `--state-every N` | off | log memory checksums, active character positions and player coordinates at blank 1 and every Nth vertical blank |
| `--check-heap` | | walk the main heap at every vertical blank and stop when it is broken |
| `--effects LIST` and others | | run effects outside the story; see [OVERLAYS.md](OVERLAYS.md) |
| `--probe list\|event:N\|map:N\|battle:N` | | inspect the disc or start a single scene from an active field |
| `--probe-at N` | | start the probe at vertical blank N (default 2050) |
| `--probe-party` | | call the game's full party debug command and select Tidus, Yuna and Auron before the probe |
| `--lose-battle` | | the party dies at `--effect-start` |
| `--hang SECONDS` | | abort with a report if no vertical blank happens for so long (30; 0: never) |

The log goes to standard error. Each line begins with the number of vertical blanks. It names the first use of every stub and
changes of the game's state: event, map, battle status, movie and menu mode, message windows, hit points in battle. When the
program stops, it prints the frame count, the characters, what the event scripts and threads wait for, and how often each stub
was called. A crash prints the frame and the call stack, and then takes the system's normal course.

### Escape menu

Escape, the Guide button or both sticks pressed together open the settings of the port. The game and its sound stand still
until the menu closes; no vertical blank happens. The menu looks like the game's own Config screen but is drawn by
`port/sdl/menu_paint.c`, with nothing from the disc.

| Page | Settings |
|---|---|
| Graphics | fullscreen, aspect ratio, resolution, picture scaling, VSync, renderer, frame counter |
| Controls | vibration strength, the key and the controller button of each button of the pad, the keys of both sticks |
| Audio | volume, sound on or off, sound while another window is in front |
| Game | speed from 1x to 4x if the computer keeps up (the sound gets higher), pause while another window is in front |
| Disc & Saves | the disc image for the next start, the folder of the memory card, the [save editor](../save-editor/README.md) if it lies next to the game |

Changes work at once and go to `settings.ini` in SDL's folder for preferences (`~/Library/Application Support/ffx-pc` on macOS,
`~/.local/share/ffx-pc` on Linux, `%APPDATA%\ffx-pc` on Windows). Without `--card` the folder `card` next to it is the memory card.
Both only hold for a run that a person plays: with `--pad` or `--clock`, or without a window, a run uses neither, so that tests
do not depend on the player's settings. Options on the command line come before the file. `ffx` without any argument opens a window
and asks for the disc image if the settings name none.

`--menu 1500 down,right,shot:/tmp/menu.png,escape` presses keys in the menu, by SDL's names, and writes pictures of it.
The menu closes when they are used up. `tests/menu.c` checks the menu without a window.

### Pad scripts

One line per press: `first count word word ...`. From vertical blank `first`, for `count` of them, the buttons are held:
`CROSS CIRCLE SQUARE TRIANGLE UP DOWN LEFT RIGHT L1 L2 L3 R1 R2 R3 START SELECT`. `LX= LY= RX= RY=` set a stick (0 to 255,
centre 128). `EVERY=60 UNTIL=9000` repeats the press every 60 vertical blanks up to 9000. Lines may overlap. `#` begins a comment. `tests/new_game.pad` is an example.

With `--clock`, the same backends and the same pad script, two runs of a program print the same log. If they do not, the game used a value that nobody
set or that depends on where the program was loaded; the log begins with that address. See "Leftover values" in
[PORTABILITY.md](PORTABILITY.md).

## Threads and time

The game expects threads with strict priorities, where a thread runs until it waits, and interrupts at the vertical blank.

- Each EE thread is a coroutine of the host (`host.h`; a pthread that hands over a token in `host_posix.c`, a fiber in
  `host_windows.c`). Exactly one runs. The scheduler in `kernel.c` picks the ready thread with the highest priority, and among
  equals the one that became ready first. The game's own tasks (`saHostTask*`) use the same coroutines.
- **Time is not the host's time.** A vertical blank happens only in `runVsync`: when all threads wait, in `sceGsSyncV`, after
  4096 calls of functions that code polls in a loop (`ffxPoll`), and in `ffxIdle`, which stands in the bodies of loops that poll
  memory. Within it, in this order: hardware, pads, sound driver, disc, the game's interrupt handlers.
- Interrupt handlers therefore never interrupt anything. Code that relied on being interrupted between two instructions would
  not work; none was found.
- Headless runs go as fast as possible. A window paces the game at 50 Hz with a small correction for the audio device.

A loop in game code that waits for memory to change needs `ffxIdle()` in its body, or the program hangs (and `--hang` reports it).

## Memory and registers

`ffxImage` holds the EE's memory from address 0 (48 MB, because a few structures lie above 32 MB); see `docs/DATA.md`. Heaps lie
inside it, so that 32-bit address words in packets and files can name them. `EE_ADDR(literal)` and `EE_INT(literal)`
(`port/include/ee_hw.h`) turn a literal address into a host pointer: RAM, the scratchpad (0x70000000, 16 KB) or a register.

A separate zero-filled region, `ffxDevkit`, backs addresses from 0x03000000 through 0x07ffffff for the debug heap, names and
model buffers. This leaves the normal image and DMA bounds unchanged. No development kit services are required for these accesses.

Registers are plain memory. `ffxHardware(address)`, behind `EE_ADDR`, first settles what was started: a DMA channel whose start
bit is set, or an IPU command, is done and its status cleared before the program can look. Copies between the scratchpad and
memory are really made; the other transfers go to the backend.

Blocks in the heaps have headers of 32 bytes instead of 16, so sizes are rounded to 32.

## Backends

The interfaces are `FfxGraphics` and `FfxSound` in `port/include/backend.h`. Each has a silent or blank implementation in
`null_backend.c`. Select them independently. A headless smoke test exercises the story and movie transitions without checking pixels.

- `port/graphics` takes DMA transfers, the VIF1 ring buffer, IPU commands and display registers. The GPU and software
  renderers share the GS setup and pixel rules. `ipu.c` decodes MPEG-2 macroblocks and converts the picture to colour.
  The game does motion compensation. Nine pictures from the first movie matched between the two renderers on macOS arm64.
  Both SDL paths also passed a ten-blank texture comparison at Besaid with [movie field handling](RENDERER.md#pal-movie-fields).
  See [RENDERER.md](RENDERER.md) for keys and captures.
- `port/sound` runs the two modules from the disc. Servers 0x1000 and 0x1001 answer requests asynchronously.
  The driver writes status back into EE memory, where scripts wait for it. See [SOUND.md](SOUND.md).

Packet addresses must use `DISC_ADDR(pointer)`. A cast to `u32` alone drops the top half of a 64-bit host pointer.

## Files

- **Disc**: ISO 9660 image, read by sector or by name. A read is done at once and reported at the next vertical blank.
- **Memory card**: a folder. Every request succeeds at once; `sceMcSync` returns the result. Paths out of the folder are refused.
- **C library**: `libc.c`. The original algorithm is used where hosts could differ (`rand`, `qsort`); `port/libm` holds
  newlib's functions for sine, arc tangent, square root and so on, so that all hosts give the same results. Single precision on
  the EE has no infinity and no NaN; the port does not imitate this.
  The game calls these functions by their usual names. So that they neither replace the host's nor are replaced by them, the
  build puts `port/include/game_libc.h` before every file of the game: `rand` is `ffx_rand` there. A new function of the
  library needs a line in that header and in `game_libc_end.h`. `libc_host.c` has the part that uses the host's library.

## Functions written from the assembly

The decompilation has no C for these. They were read from the instructions and only tested by running the game:
`Ch_Model*Packet` (0x100108 to 0x1002F0, `chr_asm.c`).

## Stubs

Each logs its first call and is counted.

| Stub | Effect on the game |
|---|---|
| Renderer `null` | no drawing, black readback, movie pictures finish immediately |
| Renderers `gs` and `soft` | VIF0 accepts uploads but does not execute MSCAL or MSCNT. [AA1 coverage](RENDERER.md) is approximate |
| IPU | chained input and intra pictures (IDEC) tested on event 213. SETVQ and PACK are missing |
| Sound `null` | transfers are discarded and playback status clears at the next vertical blank. Dialogue timing differs |
| effect overlays, only with `-DFFX_OVERLAYS=OFF` (`overlay.c`) | the stand-in reports "ready" and "ended" to the game; the effect's own logic does not happen. After a lost battle the game starts Game Over again and again, and does not go on. Normally all 584 overlays run their own code: [OVERLAYS.md](OVERLAYS.md) |
| hard disk, `host0:`, `fopen` | absent, as on a retail console without them |
| `sceMcFormat`, `sceMcSetFileInfo` | format is refused. Setting file information on a present card reports success but ignores dates and attributes |
| functions of the development kit (`devkit.c`) | return 0. Not on the disc |

Accepted without a log, because there is nothing behind them: restart of the IO processor, modules outside sound, cache
flushes, the handler for the power button.

## Tests

Set `FFX_DISC` to an absolute path. `ctest --test-dir build -R '^smoke'` runs `smoke` with silence and `smoke_sound` with
the disc driver. To run just the latter directly, use `FFX_SOUND=iop python3 tests/smoke.py build/ffx`. Each starts a new game with `tests/new_game.pad` and checks that the
program passes the known events in order: logos, title, Dream Zanarkand, stadium, highway, two battles, the scene after them. It
takes about a minute with an optimized build. `--short` stops in Dream Zanarkand. Without `FFX_DISC` it is skipped (exit code 77).

`tests/game_over.py` loses a battle, and `tests/effects.py` runs every effect overlay; see [OVERLAYS.md](OVERLAYS.md). The second takes
about a quarter of an hour.

The `save_load` and `save_load_sound` tests each use a fresh temporary card. They save and restart on
the highway, check full party HP, fight the third battle, dive, use the menu and reach the hall after two
water encounters. After saving again they collect two items, light the fire, fight both stages of Klikk,
complete the Sphere Grid tutorial and save aboard the salvage ship. From there they dive, fight piranhas
and save underwater. They start the machine, defeat Tros, return to the deck, save, then save again on arrival
at Besaid. After the beach movie they meet the team, cross the lagoon with three fights, reach the overlook
and return to the crossroads for a seventh save. They enter Besaid Village, learn the prayer and save
in the Crusaders' Lodge. They reload, visit the temple, return to Wakka's hut,
solve the Cloister of Trials and open the Destruction Sphere chest. They meet the summoner,
watch the first summoning, confirm Valefor's default name and reach the village at night.
They rest, walk to the dock in the dream and save again at the lodge in the morning.
After the ninth reload they receive the sword from Wakka, fight the dingo and flyer, cast Thunder
on the water flan and pray. They save at Besaid Promontory, reload and win the duel with Kimahri.
They switch to Yuna, summon Valefor, fight at the falls and the bridge, then save at Besaid Beach
and reload there before departure. They board the S.S. Liki, meet O'aka below deck and save
in the corridor. The twelfth reload returns to the corridor. They fight Sin on deck and
Echuilles underwater, reach Kilika and save on the dock. The thirteenth reload checks event 43 and map 116.
They follow the Sending through the movie to Kilika Inn. The fourteenth reload checks event 152 and map 127.
They meet Wakka by the wreck and enter Kilika Woods. The fifteenth reload checks event 18, map 131 and the player position at blank 2300.
They learn Lancet, cross the bridge and fight three more encounters before the stairs. The sixteenth reload
checks event 65, map 132 and the player position on Pilgrimage Road at blank 2300.
They defeat both tentacles, summon Valefor, finish Geneaux and pass the Goers. The seventeenth
reload checks event 96, map 135 and the player position in the Great Hall at blank 2300.
They solve the Kilika trials, name Ifrit and return to the woods. The test checks both summons in the fight
against Lord Ochu, the revival of Tidus and the victory. The eighteenth reload checks event 18, map 131
and the player position at the same sphere as the fifteenth save.
They return to Kilika Port, board the S.S. Winno and leave the cabin. The nineteenth reload checks
event 237, map 149 and the player position in the corridor at blank 2300.
Each overwrite must change slot 1, retain the file size and load the expected event and map in a new process.

    FFX_DISC=/absolute/path/to/disc.iso ctest --test-dir build -R '^save_load(_sound)?$' --output-on-failure
    FFX_DISC=/absolute/path/to/disc.iso python3 tests/save_load.py build/ffx --sound iop

For individual stages, **use a disposable copy of the card** with `--card` and `--clock 20260101120000`.
All stages except the last can overwrite slot 1. Start the highway save with `--pad tests/load_game.pad
--vsyncs 49300 --sound null` or `--pad tests/load_game_sound.pad --vsyncs 49300 --sound iop`.
The sound test plays the ruins twice from identical copies of the hall card. It compares
the timing of maps, events, messages, battle status, commands and HP, plus the ship save
byte for byte. Every 500 vertical blanks it also compares the save in memory, battle
random streams, IOP RAM and I/O, SPU2 RAM and registers. The positions checksum includes
each active character's ID and XYZ coordinates in pool order. The player coordinates
are also printed as three hexadecimal float bit patterns. Raw EE checksums include
native pointers such as the heap links at 0xa00000. They are logged for diagnosis.
Scratchpad checksums are compared through the ruins until event 71 on the ship.
The Sphere Grid tutorial uses temporary host addresses in scratchpad.
If the runs disagree, the test prints the first difference and retains the original
card, combined pad and full logs in a temporary directory outside the source tree.
Use the logged command with a fresh copy of the retained card per run and
`--state-every 1` for a finer comparison.

The hall uses `tests/ruins.pad` with the sound-specific ending in `tests/save_load.py` to reach the ship
sphere. The ship uses `--pad tests/ship.pad --vsyncs 12400`. From the underwater save use
`--pad tests/underwater.pad --vsyncs 49800`. The return to the ship uses `--pad tests/return.pad --vsyncs 15100`.
Load the Besaid save with `--pad tests/besaid.pad --vsyncs 47500` and the crossroads save
with `--pad tests/crossroads.pad --vsyncs 14800`. Play from the lodge through the next morning
with `--pad tests/lodge.pad --vsyncs 104300`, then reload with `--pad tests/dawn.pad --vsyncs 30200`.
Use `--pad tests/promontory.pad --vsyncs 9800` for the duel. To reach the beach, append the input
from `beach_save(sound)` in `tests/save_load.py` to a copy of that pad and run for 46200 vertical
blanks. From the beach use `--pad tests/jetty.pad --vsyncs 21000` to save aboard the S.S. Liki.
Reload with `--pad tests/corridor.pad --vsyncs 2300`. To play through to the dock, append
`tests/sin.pad` to a copy of that pad and run for 98225 vertical blanks. With IOP sound instead
append `tests/sin_sound.pad` and run for 95725. Reload with `--pad tests/dock.pad --vsyncs 2300`.
To reach the inn, append the input from `inn_save(sound)` to a copy of `tests/dock.pad` and run for 20025
vertical blanks (21961 with IOP sound). Reload with `--pad tests/inn.pad --vsyncs 2300`.
The `--save-card` option preserves the earlier lodge save from before the temple visit for the probes.

### Disc and menu probes

With `FFX_DISC` set, keep a temporary copy of the lodge save in a new directory outside the source tree.
The two probes below copy that card separately for each run.

    python3 tests/save_load.py build/ffx --save-card /tmp/ffx-lodge
    python3 tests/scenes.py build/ffx --card /tmp/ffx-lodge --jobs 6 --log /tmp/scenes --expect tests/scenes_known.txt
    python3 tests/menus.py build/ffx --card /tmp/ffx-lodge --log /tmp/menus --renderer gs

The scene sweep can also create the lodge save itself. It enumerates 320 PAL events, 311 field maps
and 862 encounters including the special startup scene. A field map loaded alone shares memory with
the current event. Battle labels select a fight directly, even if its encounter rate is zero.
An active phase must be visible at a display swap. A script that immediately ends the fight can
produce `not-ready`. The expected results include such cases and unused disc resources.
Crash signatures in the list were collected on macOS arm64. Use `--only event:322 battle:39387315`
to repeat individual probes. A successful load does not verify subsequent game progression.

The menu test uses event 322 and the debug roster. The event sets the scenario to 3205.
The test checks the menu state, the Sphere Grid player and party order. Four additional cases
use the Blitzball selection screen in event 347. With a renderer it also saves sparse screenshots.

The `graphics`, `spu2` and `menu` tests run without the disc.

## Tested hosts

- macOS arm64 with SDL 3, Metal and CoreAudio. Both smoke tests, Game Over and a card round trip ran here.
- Linux arm64 and x86-64 in Docker, built with Clang and LLD against Ubuntu target libraries. Both passed
  `graphics`, `spu2`, the silent smoke test and `save_load`.
- Windows x86-64, cross-compiled with Clang, LLD and MinGW-w64. Under Wine the unit executables returned 0 and
  the game passed the silent smoke and save/load tests. The low stack addresses of Windows fibers need special
  handling at [overlay callback boundaries](OVERLAYS.md#addresses-on-windows).

The cross-platform smoke and card runs used `-DFFX_SDL=OFF`. Separate SDL 3 builds ran in a window for 1601 fields
on Debian arm64 (Xvfb and Vulkan) and Windows x86-64 under Wine (D3D12 presentation). Both received F2 events
and queued IOP sound through the SDL dummy driver. The Wine compiler returned E_NOTIMPL for cs_5_1. A window
falls back to `soft` if compute pipeline setup fails. Physical audio, controllers and native Windows remain untested
on these hosts.

For Windows use a GNU-compatible Clang toolchain. The game uses 128-bit
integers and GNU C extensions. Use 64-bit literals such as `1ULL` for wide masks, since Windows has 32-bit `long`.

## Updates

With "Check for updates" on, a game in a window asks GitHub once a day for the newest release. The last row of the Graphics page then
installs it (`port/sdl/update_install.c`): it downloads the package of this system, compares its SHA-256 with `SHA256SUMS` of the release,
unpacks it into `ffx-update` beside the game, and moves the new game and save editor to where the old ones lie. On macOS both must be signed
by whoever signed the installed ones. The old version stays in `ffx-previous-version`; if anything fails, it goes back to its place.
Saves and settings are not touched. The new version runs from the next start.

The sums come from the same place as the package. They catch a damaged download, not a release that somebody else has published.

Builds between two releases, a program outside the folders of a release, and an app that macOS runs from a temporary copy open the page of
the release in the browser instead.
