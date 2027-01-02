# Modding Guide (`--mods` & `--dump-textures`)

The Final Fantasy X PC port has built-in support for replacing **textures (including HD upscales)**, **audio (BGM & voice)**, and **disc files**, as well as **dumping decoded PS2 textures to PNG** so you can edit or upscale them directly.

---

## 1. Where Mods Are Loaded From

Pass `--mods PATH` (or set `FFX_MODS=PATH`), or drop a `mods/` folder in one of the auto-discovered locations (checked in order):

1. Next to the executable (`<bin_dir>/mods`)
2. Current working directory (`./mods`)
3. User preferences folder:
   - **macOS**: `~/Library/Application Support/ffx-pc/mods`
   - **Linux**: `~/.local/share/ffx/mods`
   - **Windows**: `%APPDATA%\ffx\mods`

Directory structure inside `mods/`:

```text
mods/
├── textures/   # Replacement PNG textures (any resolution — HD upscales supported)
├── audio/      # Replacement WAV audio (BGM tracks and voice streams)
└── disc/       # Replacement raw disc files or sector overrides
```

---

## 2. Dumping Textures (`--dump-textures`)

To export every decoded PS2 texture the game draws into ready-to-edit 32-bit RGBA PNG files:

```bash
./ffx --disc /path/to/ffx.iso --window --renderer hw --dump-textures ./my_mods
```

- Textures are written to `./my_mods/textures/` using the exact naming convention expected by `--mods`:
  - Disc group textures: `<group>_<file>_<offset>.png` (e.g. `19_32_131648.png`)
  - Executable textures: `exe_<offset>.png`
- Each unique texture is exported **once per session**, and **existing files on disk are never overwritten** — so you can safely re-run across sessions without losing edits.
- When you exit, the port prints how many textures were dumped.

---

## 3. Replacing Textures (HD Texture Packs)

1. Edit or upscale any dumped PNG in `./my_mods/textures/` (standard 32-bit RGBA PNGs at any power-of-two or arbitrary resolution, e.g. 2x / 4x / 8x).
2. Launch the game pointing `--mods` at the same folder:

```bash
./ffx --disc /path/to/ffx.iso --window --renderer hw --mods ./my_mods
```

Supported filename layouts inside `mods/textures/`:
- `<group>_<file>_<offset>.png` or `<group>/<file>@<offset>.png`
- `exe_<offset>.png` or `exe/<offset>.png`

Replacement textures are loaded automatically in both the native **`hw`** GPU renderer and the **`gs`** reference renderer.

---

## 4. Replacing Audio (`mods/audio/`)

Drop 16-bit PCM `.wav` files (stereo or mono, any sample rate — automatically resampled to 48 kHz) into `mods/audio/`:

- **BGM tracks**: `bgm_<id>.wav` (supports standard RIFF `smpl` loop points for seamless looping)
- **Voice streams**: `voice_<sector_hex>.wav`

Audio replacements are active when using `--sound native`.

---

## 5. Replacing Disc Files (`mods/disc/`)

Place replacement files inside `mods/disc/` matching either the disc path or sector hex override. Any file not present in `mods/disc/` falls back transparently to your original `.iso`.

---

## 6. Inspecting Active Texture Sources

If you want a text log of texture and palette sources from a specific vertical blank without writing PNGs, use:

```bash
./ffx --disc /path/to/ffx.iso --list-textures 1000 textures.txt
```
