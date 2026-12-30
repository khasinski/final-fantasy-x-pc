//! CLI interface for `ffx-save-editor`.

use crate::card_dir::{
    find_slot_in_card_dir, list_card_dir_saves, read_card_dir_save, write_card_dir_save,
};
use crate::ffx_hd::{read_hd_or_raw_save, write_hd_save, write_raw_save};
use crate::mc_ps2::Ps2MemCard;
use crate::save::{
    find_preset, format_play_time, item_name, FfxSave, SaveRegion, SaveSnapshotJson,
    CHAPTER_PRESETS, CHARACTER_NAMES, STAT_NAMES,
};
use anyhow::{anyhow, bail, Context, Result};
use clap::{Parser, Subcommand};
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Parser, Debug)]
#[command(
    name = "ffx-save-editor",
    version,
    about = "Final Fantasy X Save Editor (PCSX2 .ps2, ffx-pc card folders, FFX HD Remaster PC)"
)]
pub struct Cli {
    /// Optional save file, .ps2 memory card, or ffx-pc card folder to open in GUI mode
    pub path: Option<PathBuf>,

    #[command(subcommand)]
    pub command: Option<Command>,
}

#[derive(Subcommand, Debug)]
pub enum Command {
    /// Inspect a .ps2 memory card, ffx-pc card folder, or FFX HD PC / raw save file
    Inspect {
        path: PathBuf,
        #[arg(long)]
        slot: Option<u8>,
    },
    /// Edit fields on a save and write updated output (with recalculated CRC16)
    Edit {
        path: PathBuf,
        #[arg(long)]
        slot: Option<u8>,
        #[arg(long)]
        out: Option<PathBuf>,
        #[arg(long)]
        gil: Option<i32>,
        #[arg(long)]
        play_seconds: Option<i32>,
        #[arg(long)]
        name: Option<String>,
        #[arg(long)]
        heal: bool,
        #[arg(long)]
        max_party: bool,
        #[arg(long)]
        all_items: bool,
        #[arg(long)]
        all_albhed: bool,
        #[arg(long)]
        story_progress: Option<u16>,
    },
    /// Warp a save to a curated chapter/location preset (use `presets` to list)
    Warp {
        path: PathBuf,
        #[arg(long)]
        preset: String,
        #[arg(long)]
        slot: Option<u8>,
        #[arg(long)]
        out: Option<PathBuf>,
        /// Also bring the party up to what it is like at that point of the story
        #[arg(long)]
        party: bool,
    },
    /// List all built-in chapter warp presets
    Presets,
    /// Convert a save between PCSX2 .ps2, ffx-pc card folder, FFX HD PC, and raw 0x64F8
    Convert {
        src: PathBuf,
        dst: PathBuf,
        #[arg(long)]
        slot: Option<u8>,
        #[arg(long, default_value_t = 0)]
        dst_slot: u8,
        /// Target format: ps2, card, hd, raw
        #[arg(long, default_value = "card")]
        format: String,
        /// Target PS2 region for card/ps2 output: pal, usa, jp-intl, jp, intl
        #[arg(long, default_value = "pal")]
        region: String,
    },
    /// Export a save to JSON
    ExportJson {
        path: PathBuf,
        out: PathBuf,
        #[arg(long)]
        slot: Option<u8>,
    },
    /// Apply a JSON snapshot onto a base save and write output
    ImportJson {
        json: PathBuf,
        base: PathBuf,
        out: PathBuf,
        #[arg(long)]
        slot: Option<u8>,
    },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SourceKind {
    Ps2Card,
    CardDir,
    File,
}

pub fn detect_source_kind(path: &Path) -> SourceKind {
    if path.is_dir() {
        return SourceKind::CardDir;
    }
    if let Some(ext) = path.extension().and_then(|e| e.to_str()) {
        if ext.eq_ignore_ascii_case("ps2") || ext.eq_ignore_ascii_case("mcd") {
            return SourceKind::Ps2Card;
        }
    }
    SourceKind::File
}

pub fn load_save_from_source(
    path: &Path,
    slot: Option<u8>,
) -> Result<(FfxSave, SaveRegion, u8, Option<String>)> {
    match detect_source_kind(path) {
        SourceKind::Ps2Card => {
            let mc = Ps2MemCard::open(path)?;
            let saves = mc.list_ffx_saves()?;
            if saves.is_empty() {
                bail!("No FFX saves found inside {}", path.display());
            }
            let info = if let Some(s) = slot {
                saves
                    .iter()
                    .find(|x| x.slot_index == s)
                    .ok_or_else(|| anyhow!("Slot {} not found in {}", s, path.display()))?
            } else {
                &saves[0]
            };
            let save = mc.read_ffx_save(&info.dir_name)?;
            Ok((save, info.region, info.slot_index, Some(info.dir_name.clone())))
        }
        SourceKind::CardDir => {
            let info = find_slot_in_card_dir(path, slot)?;
            let save = read_card_dir_save(path, &info.dir_name)?;
            Ok((save, info.region, info.slot_index, Some(info.dir_name)))
        }
        SourceKind::File => {
            let save = read_hd_or_raw_save(path)?;
            let s = save.slot();
            Ok((save, SaveRegion::Pal, s, None))
        }
    }
}

pub fn save_back_to_source(
    path: &Path,
    region: SaveRegion,
    slot: u8,
    save: &mut FfxSave,
) -> Result<()> {
    match detect_source_kind(path) {
        SourceKind::Ps2Card => {
            let mut mc = Ps2MemCard::open(path)?;
            mc.write_ffx_save(region, slot, save)?;
            mc.save(path)?;
            Ok(())
        }
        SourceKind::CardDir => {
            write_card_dir_save(path, region, slot, save)?;
            Ok(())
        }
        SourceKind::File => {
            if !save.hd_trailer.is_empty() {
                write_hd_save(path, save)
            } else {
                write_raw_save(path, save)
            }
        }
    }
}

pub fn run_cli(cmd: Command) -> Result<()> {
    match cmd {
        Command::Inspect { path, slot } => cmd_inspect(&path, slot),
        Command::Edit {
            path,
            slot,
            out,
            gil,
            play_seconds,
            name,
            heal,
            max_party,
            all_items,
            all_albhed,
            story_progress,
        } => {
            let (mut save, region, src_slot, _) = load_save_from_source(&path, slot)?;
            if let Some(g) = gil {
                save.set_gil(g);
            }
            if let Some(sec) = play_seconds {
                save.set_play_seconds(sec);
            }
            if let Some(n) = name {
                save.set_tidus_name(&n);
            }
            if heal {
                save.heal_all();
            }
            if max_party {
                save.max_party();
            }
            if all_items {
                save.fill_common_items();
            }
            if all_albhed {
                save.unlock_all_al_bhed();
            }
            if let Some(sp) = story_progress {
                save.set_story_progress(sp);
            }
            save.sync_summary_and_checksum();
            let target = out.as_deref().unwrap_or(&path);
            save_back_to_source(target, region, src_slot, &mut save)?;
            println!(
                "Saved {} (CRC16=0x{:04X}, Gil={}, Time={})",
                target.display(),
                save.header_checksum(),
                save.gil(),
                format_play_time(save.play_seconds())
            );
            Ok(())
        }
        Command::Warp {
            path,
            preset,
            slot,
            out,
            party,
        } => {
            let p = find_preset(&preset).ok_or_else(|| {
                anyhow!(
                    "Unknown preset '{}'. Run `ffx-save-editor presets` to list available presets.",
                    preset
                )
            })?;
            let (mut save, region, src_slot, _) = load_save_from_source(&path, slot)?;
            save.apply_warp_preset(p);
            if party {
                save.party_for(p);
            }
            save.sync_summary_and_checksum();
            let target = out.as_deref().unwrap_or(&path);
            save_back_to_source(target, region, src_slot, &mut save)?;
            println!(
                "Warped {} to '{}' (event={}, map={}, area={}, CRC16=0x{:04X})",
                target.display(),
                p.label,
                p.event_id,
                p.map_id,
                p.area_id,
                save.header_checksum()
            );
            Ok(())
        }
        Command::Presets => {
            println!("{:<18} {:<34} {:>5} {:>5} {:>5} {:>6}", "ID", "Location", "Event", "Map", "Area", "Story");
            for p in CHAPTER_PRESETS {
                println!(
                    "{:<18} {:<34} {:>5} {:>5} {:>5} {:>6}",
                    p.id,
                    p.label,
                    p.event_id,
                    p.map_id,
                    p.area_id,
                    p.story_progress.map(|v| v.to_string()).unwrap_or_else(|| "-".into())
                );
            }
            Ok(())
        }
        Command::Convert {
            src,
            dst,
            slot,
            dst_slot,
            format,
            region,
        } => {
            let (mut save, _src_region, _src_slot, _) = load_save_from_source(&src, slot)?;
            let target_region = SaveRegion::parse_str(&region)?;
            save.set_slot(dst_slot);
            save.sync_summary_and_checksum();
            match format.to_ascii_lowercase().as_str() {
                "card" | "ffx-pc" => {
                    let saved = write_card_dir_save(&dst, target_region, dst_slot, &mut save)?;
                    println!(
                        "Converted to ffx-pc card folder: {} (CRC16=0x{:04X})",
                        saved.display(),
                        save.header_checksum()
                    );
                }
                "ps2" | "pcsx2" => {
                    if !dst.exists() {
                        bail!(
                            "Target .ps2 memory card {} must already exist (create/format an 8MB card in PCSX2 or copy an existing .ps2 card)",
                            dst.display()
                        );
                    }
                    let mut mc = Ps2MemCard::open(&dst)?;
                    let dir = mc.write_ffx_save(target_region, dst_slot, &mut save)?;
                    mc.save(&dst)?;
                    println!(
                        "Converted into PCSX2 memory card {} -> {} (CRC16=0x{:04X})",
                        dst.display(),
                        dir,
                        save.header_checksum()
                    );
                }
                "hd" | "pc" => {
                    write_hd_save(&dst, &mut save)?;
                    println!(
                        "Converted to FFX HD Remaster PC save: {} (26,920 bytes, CRC16=0x{:04X})",
                        dst.display(),
                        save.header_checksum()
                    );
                }
                "raw" => {
                    write_raw_save(&dst, &mut save)?;
                    println!(
                        "Converted to raw FFX save: {} (25,848 bytes, CRC16=0x{:04X})",
                        dst.display(),
                        save.header_checksum()
                    );
                }
                other => bail!("Unknown format '{}'. Expected: ps2, card, hd, raw", other),
            }
            Ok(())
        }
        Command::ExportJson { path, out, slot } => {
            let (save, _, _, _) = load_save_from_source(&path, slot)?;
            let snap = save.to_snapshot_json();
            let json = serde_json::to_string_pretty(&snap)?;
            fs::write(&out, json).with_context(|| format!("Failed to write {}", out.display()))?;
            println!("Exported JSON snapshot to {}", out.display());
            Ok(())
        }
        Command::ImportJson {
            json,
            base,
            out,
            slot,
        } => {
            let text = fs::read_to_string(&json)
                .with_context(|| format!("Failed to read {}", json.display()))?;
            let snap: SaveSnapshotJson = serde_json::from_str(&text)?;
            let (mut save, region, src_slot, _) = load_save_from_source(&base, slot)?;
            save.apply_snapshot_json(&snap);
            save_back_to_source(&out, region, src_slot, &mut save)?;
            println!(
                "Imported JSON snapshot into {} (CRC16=0x{:04X})",
                out.display(),
                save.header_checksum()
            );
            Ok(())
        }
    }
}

fn cmd_inspect(path: &Path, slot: Option<u8>) -> Result<()> {
    match detect_source_kind(path) {
        SourceKind::Ps2Card => {
            let mc = Ps2MemCard::open(path)?;
            let saves = mc.list_ffx_saves()?;
            println!("PCSX2 Memory Card: {} ({} FFX saves)", path.display(), saves.len());
            for info in &saves {
                let s = mc.read_ffx_save(&info.dir_name)?;
                let loc = s.location();
                println!(
                    "  [slot {:02}] {:<22} {:?}  Time={}  Gil={}  Event={} Map={} Area={} Story={}  CRC=0x{:04X} ({})",
                    info.slot_index,
                    info.dir_name,
                    info.region,
                    format_play_time(s.play_seconds()),
                    s.gil(),
                    loc.event_id,
                    loc.map,
                    loc.area,
                    s.story_progress(),
                    s.header_checksum(),
                    if s.checksum_valid() { "OK" } else { "INVALID" }
                );
            }
            if let Some(s) = slot {
                let (save, _, _, _) = load_save_from_source(path, Some(s))?;
                print_save_details(&save);
            } else if saves.len() == 1 {
                let save = mc.read_ffx_save(&saves[0].dir_name)?;
                print_save_details(&save);
            }
        }
        SourceKind::CardDir => {
            let saves = list_card_dir_saves(path)?;
            println!("ffx-pc Card Folder: {} ({} FFX saves)", path.display(), saves.len());
            for info in &saves {
                let s = read_card_dir_save(path, &info.dir_name)?;
                let loc = s.location();
                println!(
                    "  [slot {:02}] {:<22} {:?}  Time={}  Gil={}  Event={} Map={} Area={} Story={}  CRC=0x{:04X} ({})",
                    info.slot_index,
                    info.dir_name,
                    info.region,
                    format_play_time(s.play_seconds()),
                    s.gil(),
                    loc.event_id,
                    loc.map,
                    loc.area,
                    s.story_progress(),
                    s.header_checksum(),
                    if s.checksum_valid() { "OK" } else { "INVALID" }
                );
            }
            if let Some(s) = slot {
                let (save, _, _, _) = load_save_from_source(path, Some(s))?;
                print_save_details(&save);
            } else if saves.len() == 1 {
                let save = read_card_dir_save(path, &saves[0].dir_name)?;
                print_save_details(&save);
            }
        }
        SourceKind::File => {
            let save = read_hd_or_raw_save(path)?;
            println!(
                "FFX Save File: {} ({})",
                path.display(),
                if save.hd_trailer.is_empty() {
                    "PS2 Raw 0x64F8"
                } else {
                    "FFX HD Remaster PC"
                }
            );
            print_save_details(&save);
        }
    }
    Ok(())
}

fn print_save_details(save: &FfxSave) {
    let loc = save.location();
    println!("--- Save Details ---");
    println!(
        "  Tidus Name: {}  |  Slot: {}  |  Play Time: {}  |  Gil: {}  |  Battles: {}",
        save.tidus_name(),
        save.slot(),
        format_play_time(save.play_seconds()),
        save.gil(),
        save.battle_count()
    );
    println!(
        "  Location: event={} (prev={}), map={} (prev={}), entry={}, area={}, story={}",
        loc.event_id,
        loc.previous_event_id,
        loc.map,
        loc.previous_map,
        loc.entry,
        loc.area,
        save.story_progress()
    );
    println!(
        "  Al Bhed Primers: {}/26 (0x{:07X})  |  CRC16: hdr=0x{:04X} body=0x{:04X} calc=0x{:04X} [{}]",
        save.al_bhed_flags().count_ones(),
        save.al_bhed_flags(),
        save.header_checksum(),
        save.body_checksum(),
        save.compute_crc16(),
        if save.checksum_valid() { "VALID" } else { "MISMATCH" }
    );
    println!("  Party:");
    for id in 0..8 {
        let m = save.party_member(id);
        if m.max_hp > 0 || m.has_joined() || m.in_party() {
            println!(
                "    {:<8} HP {:>5}/{:<5} MP {:>4}/{:<4} S.Lv {:>2}  STR {:>3} DEF {:>3} MAG {:>3} MDF {:>3} AGI {:>3} LCK {:>3}  flags=0x{:02X}",
                CHARACTER_NAMES[id],
                m.hp,
                m.max_hp,
                m.mp,
                m.max_mp,
                m.sphere_levels,
                m.stats[0],
                m.stats[1],
                m.stats[2],
                m.stats[3],
                m.stats[4],
                m.stats[5],
                m.party_flags
            );
        }
    }
    let _ = STAT_NAMES;
    let items: Vec<_> = (0..256)
        .map(|i| save.item(i))
        .filter(|it| it.id != 0x00FF && it.id != 0 && it.count > 0)
        .take(12)
        .collect();
    if !items.is_empty() {
        print!("  Items (first {}): ", items.len());
        let parts: Vec<String> = items
            .iter()
            .map(|it| format!("{} x{}", item_name(it.id), it.count))
            .collect();
        println!("{}", parts.join(", "));
    }
}
