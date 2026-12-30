# FFX Save Editor (`ffx-save-editor`)

Cross-format Final Fantasy X Save Editor written in Rust (`eframe` / `egui` + `rfd` + `clap`), supporting:
- **PCSX2 `.ps2` 8 MB Memory Card images** (both 528-byte ECC and 512-byte raw formats, full PS2 MC FAT filesystem read/write + Hamming ECC recalculation)
- **`ffx-pc` host memory card folders** (`BESCES-50490FF0906XX`, `BASLUS-20312*`, `BISLPS-25088*`, `BISLPS-25050*`, `BISLPM-67513*` + `icon.sys`)
- **`.psu` files** (one save, as uLaunchELF and save sites write them)
- **Final Fantasy X HD Remaster (PC / Steam)** save files (`ffx_000`..`ffx_200`, 26,920 bytes, preserving trailing PC extension data)

Uses the exact FFX CRC-16/CCITT checksum algorithm (`TkCalcCrc16` from `src/game/menu/tk/tk_hdd.c`).

## Build

```bash
cd save-editor
cargo build --release
```

## Window

```bash
./target/release/ffx-save-editor            # finds the cards of ffx-pc and PCSX2 by itself
./target/release/ffx-save-editor PATH       # opens a .ps2 card, a card folder, a .psu file or an FFX HD save
```

The window looks and works like the Escape menu of the port: arrows select and change (with Shift by ten), Tab turns the
page, Enter confirms. Files can be dropped on it. The black line at the top explains the chosen row.

- **Saves, Story, Party, Items, Equipment, Collection, Copy to...** hold what most people need. The rows named *More...*
  open the rest: story counter, exact location, base values, overdrive modes, flags, raw inventory slots.
- Nothing is written before *Save*. Undo goes back step by step, and *see changes* lists what will be written.
- Every file is copied before it is written. *Saves, Backups* puts any of the last 40 versions back.
- If the game has saved in the meantime, the editor asks before it overwrites.
- *Copy to...* adds the save to another card in a free slot, for example from PCSX2 to ffx-pc.

`examples/drive.rs` runs the window by a script and takes pictures of it.

## Notes on the data

- After loading, the game goes on at the event in `resume` (0xB8) and the snapshot (0xC0). A change of the location alone
  has no effect; `FfxSave::go_to` sets all three.
- The game computes stats from the base values, the Sphere Grid and the equipment when it loads a save.
- `src/save/names.rs` has the names of the game's tables and the map and place of each event, read from the running port
  with the PAL disc.

## CLI Mode

```bash
# Inspect any .ps2 card, ffx-pc card folder, or FFX HD PC save
ffx-save-editor inspect Mcd001.ps2 --slot 0

# Edit Gil, party, items, Al Bhed primers, story progress (recalculates CRC16)
ffx-save-editor edit card_dir --slot 0 --gil 9999999 --all-albhed --heal --max-party

# Warp to any of 25 built-in chapter/scene presets
ffx-save-editor presets
ffx-save-editor warp card_dir --slot 0 --preset macalania-lake

# Bidirectional conversion between PCSX2 .ps2, ffx-pc card folder, and FFX HD PC
ffx-save-editor convert Mcd001.ps2 ./card_out --slot 2 --dst-slot 0 --format card --region pal
ffx-save-editor convert Mcd001.ps2 ./ffx_001 --slot 2 --format hd
ffx-save-editor convert ./ffx_001 Mcd001.ps2 --dst-slot 3 --format ps2 --region pal

# JSON export / import
ffx-save-editor export-json Mcd001.ps2 save.json --slot 0
ffx-save-editor import-json save.json Mcd001.ps2 out_card --slot 0
```
