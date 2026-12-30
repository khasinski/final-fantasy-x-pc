# FFX Save Editor (`ffx-save-editor`)

Cross-format Final Fantasy X Save Editor written in Rust (`eframe` / `egui` + `rfd` + `clap`), supporting:
- **PCSX2 `.ps2` 8 MB Memory Card images** (both 528-byte ECC and 512-byte raw formats, full PS2 MC FAT filesystem read/write + Hamming ECC recalculation)
- **`ffx-pc` host memory card folders** (`BESCES-50490FF0906XX`, `BASLUS-20312*`, `BISLPS-25088*`, `BISLPS-25050*`, `BISLPM-67513*` + `icon.sys`)
- **Final Fantasy X HD Remaster (PC / Steam)** save files (`ffx_000`..`ffx_200`, 26,920 bytes, preserving trailing PC extension data)

Uses the exact FFX CRC-16/CCITT checksum algorithm (`TkCalcCrc16` from `src/game/menu/tk/tk_hdd.c`).

## Build

```bash
cd save-editor
cargo build --release
```

## GUI Mode

```bash
./target/release/ffx-save-editor                       # Launch desktop GUI
./target/release/ffx-save-editor path/to/Mcd001.ps2    # Open PCSX2 card directly
./target/release/ffx-save-editor path/to/card_dir      # Open ffx-pc folder directly
./target/release/ffx-save-editor path/to/ffx_001       # Open FFX HD PC save directly
```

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
