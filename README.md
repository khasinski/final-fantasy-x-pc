# Final Fantasy X PC Port

[![Discord](https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?logo=discord&logoColor=white)](https://discord.gg/arQfTWVf95)

![Final Fantasy X PC Port — 21:9 Ultrawide](docs/hero_21_9.png)

A native PC port of **Final Fantasy X** (PS2) built from the
[decompilation](https://github.com/khasinski/final-fantasy-x-decomp).
Targets **macOS (Apple Silicon)**, **Linux (arm64 / x86-64)**, and **Windows (x86-64)**.

> **No game data is included in this repository.** You must supply your own PS2 disc image (`.iso`).
> Supported regions: **PAL** (`SCES_504.90`, primary), **USA** (`SLUS_203.12`), **Japan** (`SLPS_250.50`), **Japan International** (`SLPS_250.88`), and **International**.

---

## Highlights

- **Native Hardware GPU Renderer (`--renderer hw`)** — SDL3 GPU backend (Metal / Vulkan / D3D12) with GPU 3D static map batching, 1x–5x internal resolution scaling, 8x anisotropic filtering, CAS sharpening, subtle bloom, color polish, and optional CRT filter (`--enhance`). Also includes reference GS (`--renderer gs`) and software (`--renderer soft`) renderers.
- **Native Widescreen & Ultrawide (`--aspect`)** — `4:3`, `16:10`, `16:9`, `21:9`, and `auto` (matches exact window/monitor ratio, e.g. 3440x1440 without pillarboxes) support, including native widescreen Sphere Grid projection, widescreen Escape settings menu, and automatic FMV letterbox cropping.
- **High-Fidelity Audio (`--sound iop --audio-hq`)** — Full PS2 IOP SPU2 sound driver with 32-bit float mixing, cubic resampling, and PS2-accurate reverb, plus a native C sound mode (`--sound native`).
- **Detailed Character Models (`--high-poly`)** — Use detailed cutscene character models (`c101–c108`, plus wedding outfits `c121`/`c122`) everywhere with live toggling, articulated 5-bone fingers, voice-driven talking mouths, and facial expressions/blinks driven by the original models.
- **Modding & HD Textures (`--mods`, `--dump-textures`)** — Dump decoded RGBA PNG textures from the game and load HD texture, audio, and disc file replacements. See [docs/MODS.md](docs/MODS.md).
- **Quality-of-Life & Bugfixes** — Quick Save/Load, periodic autosave, Cutscene Skip, Auto-Battle, Free Camera, Save Sphere Anywhere, live performance HUD, 1x–4x game speed, and optional fixes for original PS2 bugs (`--bugfixes on`).
- **Save Editor (`save-editor/`)** — Edits party, Sphere Grid, equipment, items and story, travels to any chapter, and copies saves between this port, PCSX2 and the HD Remaster. Opens from **Escape → Disc & Saves**.
- **ATEL Studio Debugger (`--atel-debug`)** — Built-in remote event-script inspector and live editor (`tools/atel_studio.py`).
- **Automated Verification** — End-to-end scripted story runs (`smoke`, `save_load`, `game_over`, `gpu_memory`, `atel_debugger`, `spu2`, `graphics`, `menu`, `regions`, and more) covering 19 reloaded memory-card saves through Dream Zanarkand, Baaj, Besaid, S.S. Liki, Kilika, and S.S. Winno.

---

## Build

Requires CMake, Ninja, Clang (or MSVC/GCC), Python 3, and SDL3 (for windowed builds).

```bash
cmake -B build -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=RelWithDebInfo -DFFX_SDL=ON
cmake --build build
```

Optional build flags:
- `-DFFX_REGION=pal|usa|jp|jp-intl|intl` — target regional executable layout (default `pal`).
- `-DFFX_OVERLAYS=OFF` — skip compiling the 3,400 effect overlays for faster iteration.

---

## Play

Launch with your PS2 disc image:

```bash
./build/ffx --disc /path/to/ffx.iso --window --renderer hw --scale 4 --aspect 16:9 --enhance
```

Or run `./build/ffx` with no arguments to open the window and select your disc image from the UI. Settings and the virtual memory card are stored automatically in your platform preferences folder (`~/Library/Application Support/ffx-pc` on macOS, `~/.local/share/ffx-pc` on Linux, `%APPDATA%\ffx-pc` on Windows).

### Useful CLI Options

| Option | Meaning |
|---|---|
| `--disc PATH` / `FFX_DISC` | PS2 disc image (`.iso`) or folder containing one |
| `--window`, `--fullscreen` | Open a playable SDL3 window or start fullscreen |
| `--renderer hw\|gs\|soft\|null` | Hardware GPU (`hw`, default in window), GS reference (`gs`), software (`soft`), or headless (`null`) |
| `--scale 1..5` | Internal resolution multiplier (1x–5x) |
| `--aspect 4:3\|16:10\|16:9\|21:9\|auto` | Aspect ratio (`auto` matches the window/display ratio; default `4:3`) |
| `--enhance` | Enable CAS sharpening, subtle bloom, and color polish |
| `--high-poly` | Use detailed cutscene models (`c101–c108`, wedding) with live fingers, mouths & blinks |
| `--mods PATH` / `FFX_MODS` | Folder with HD texture, audio, and disc replacements ([docs/MODS.md](docs/MODS.md)) |
| `--dump-textures DIR` | Export decoded RGBA PNG textures for modding |
| `--bugfixes on\|off` | Toggle optional fixes for original PS2 bugs |
| `--sound iop\|native\|null` | IOP SPU2 driver (`iop`, default in window), native C audio (`native`), or silent (`null`) |
| `--audio-hq` | Enable 32-bit float cubic-resampled SPU2 audio |
| `--card PATH` | Folder used as Memory Card slot 1 |
| `--atel-debug` | Start the ATEL script debugger server (pair with `python3 tools/atel_studio.py --open`) |

See [docs/PLATFORM.md](docs/PLATFORM.md) for the complete list of CLI flags, headless capture, video dumping, and probing options.

### Controls & Hotkeys

Press **Escape** (or the gamepad **Guide** button / **L3 + R3**) at any time to open the in-game settings menu (Graphics, Controls, Audio, Game, Enhancements, Disc & Saves).

| Key | Action |
|---|---|
| `Esc` | Open / close settings menu |
| `Tab` (hold) | Fast-forward |
| `F2` | Cycle renderer (`hw` / `gs` / `soft`) |
| `F3` | Cycle game speed (`1x` / `2x` / `4x`) |
| `F4` | Toggle live performance HUD |
| `F5` | Toggle cutscene skip |
| `F6` / `F9` | Quick Save / Quick Load |
| `F7` | Toggle Auto-Battle |
| `F8` | Toggle Free Camera (`+` / `-` adjusts speed) |
| `F10` | Open Save Sphere anywhere |
| `F11` | Toggle fullscreen |

---

## Testing

```bash
FFX_DISC=/absolute/path/to/disc.iso ctest --test-dir build --output-on-failure
```

To verify decomp linkage and data conversion:

```bash
python3 tools/link_report.py build ../final-fantasy-x-decomp
python3 tools/check_data.py build ../final-fantasy-x-decomp
```

---

## Packaging & macOS Release

Build a redistributable bundle (and on macOS, sign with Developer ID and notarize with Apple):

```bash
# Local package
(cd save-editor && cargo build --release)
python3 tools/package.py --target macos-arm64 --build build --version 0.1-alpha \
  --editor save-editor/target/release/ffx-save-editor

# Signed & notarized macOS release. SDL3 of Homebrew only runs on the system it was made for, so build a static one
# (-DSDL_SHARED=OFF -DSDL_STATIC=ON) and then the game, both with -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0
python3 tools/package.py --target macos-arm64 --build build --version 0.1-alpha \
  --editor save-editor/target/release/ffx-save-editor \
  --sign-identity "Developer ID Application: Your Name (TEAMID)"
FFX_NOTARY_PROFILE="your-notarytool-profile" \
  ./tools/release/notarize.sh dist/0.1-alpha/ffx-macos-arm64-0.1-alpha.zip
```

---

## Branches

- `decomp` is a generated copy of the decompiled sources. Do not edit it.
- `main` is the port. It merges `decomp`.

To import new work from the decompilation:

```bash
git switch decomp
python3 tools/import_decomp.py ../final-fantasy-x-decomp && git add -A && git commit -m "Import decomp"
git switch main && git merge decomp
```

When merging into a branch that tracks `PORT_OWNED`, start with `git merge --no-ff --no-commit decomp` in a clean tree, then restore port-owned files with `git restore --source=HEAD --staged --worktree --pathspec-from-file=PORT_OWNED` and review upstream changes by hand.

`tools/import_decomp.py` strips PS2-only constructs (register pins, empty `asm` statements, EE assembly). `UPSTREAM` records the imported commit. Fixes that also apply to the PS2 build belong in the decomp repository.

---

## Layout

| Path | Content |
|---|---|
| `src/game`, `include`, `overlays` | Game code from the decomp, adapted where the port needs it |
| `port` | Platform layer, SDL3 GPU/software renderers, SPU2/native sound, disc/card I/O |
| `port/data` | Generated storage for original static data (`tools/gen_data.py`) and loader |
| `port/overlays` | 64-bit host effect overlays generated by `tools/gen_overlays.py` |
| `port/third_party` | `stb_truetype` (public domain / MIT) and IBM Plex Sans (SIL OFL) for the Escape menu |
| `packaging`, `tools/release` | Bundling scripts, icons (`tools/gen_icon.py`), macOS entitlements, Developer ID signing & notarization |
| `tools/atel_studio.py` | Web GUI debugger & live editor for ATEL event scripts |
| `docs/PLATFORM.md` | CLI options, threads, memory model, and backend architecture |
| `docs/RENDERER.md` | Hardware GPU, GS, and software renderers, widescreen, and movie fields |
| `docs/SOUND.md` | IOP sound driver, SPU2 emulation, HQ audio, and WAV recording |
| `docs/DATA.md` | How original static data is loaded from the user's disc image |
| `docs/OVERLAYS.md` | Effect overlays and overlay tests |
| `docs/PORTABILITY.md` | PS2 assumptions and portability notes |
| `docs/ROADMAP.md` | Remaining PS2-isms and roadmap |
| `tests` | Scripted story runs, save/load tests, Game Over, GPU memory, and unit tests |
