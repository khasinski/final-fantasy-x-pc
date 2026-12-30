//! `ffx-pc` host memory card folder reader & writer (`card/<DIR>/<DIR>` + `icon.sys`).

use crate::save::{FfxSave, SaveRegion, SAVE_FILE_SIZE};
use anyhow::{anyhow, Context, Result};
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone)]
pub struct CardDirSlotInfo {
    pub dir_name: String,
    pub file_path: PathBuf,
    pub region: SaveRegion,
    pub slot_index: u8,
}

pub fn list_card_dir_saves(card_root: &Path) -> Result<Vec<CardDirSlotInfo>> {
    let mut results = Vec::new();
    if !card_root.is_dir() {
        return Ok(results);
    }
    for entry in fs::read_dir(card_root)
        .with_context(|| format!("Failed to read directory {}", card_root.display()))?
    {
        let entry = entry?;
        let path = entry.path();
        if !path.is_dir() {
            continue;
        }
        let dir_name = entry.file_name().to_string_lossy().into_owned();
        let save_file = path.join(&dir_name);
        if save_file.is_file() {
            let meta = fs::metadata(&save_file)?;
            if meta.len() as usize == SAVE_FILE_SIZE {
                let slot_index = dir_name
                    .get(dir_name.len().saturating_sub(2)..)
                    .and_then(|s| s.parse::<u8>().ok())
                    .unwrap_or(0);
                results.push(CardDirSlotInfo {
                    region: SaveRegion::from_dir_name(&dir_name),
                    dir_name,
                    file_path: save_file,
                    slot_index,
                });
            }
        }
    }
    results.sort_by(|a, b| a.dir_name.cmp(&b.dir_name));
    Ok(results)
}

pub fn read_card_dir_save(card_root: &Path, dir_name: &str) -> Result<FfxSave> {
    let file_path = card_root.join(dir_name).join(dir_name);
    let bytes = fs::read(&file_path)
        .with_context(|| format!("Failed to read {}", file_path.display()))?;
    FfxSave::from_bytes(&bytes)
}

pub fn write_card_dir_save(
    card_root: &Path,
    region: SaveRegion,
    slot: u8,
    save: &mut FfxSave,
) -> Result<PathBuf> {
    let dir_name = region.save_dir_name(slot);
    let slot_dir = card_root.join(&dir_name);
    fs::create_dir_all(&slot_dir)
        .with_context(|| format!("Failed to create {}", slot_dir.display()))?;

    save.set_slot(slot);
    let bytes = save.to_ps2_bytes();
    let save_path = slot_dir.join(&dir_name);
    fs::write(&save_path, &bytes)
        .with_context(|| format!("Failed to write {}", save_path.display()))?;

    let icon_sys_path = slot_dir.join("icon.sys");
    if !icon_sys_path.exists() {
        let icon_sys = build_default_icon_sys(slot, save.play_seconds(), &region);
        fs::write(&icon_sys_path, &icon_sys)?;
    }

    Ok(save_path)
}

/// Converts ASCII text to full-width Shift-JIS bytes matching PS2 `icon.sys` spec.
fn ascii_to_fullwidth_sjis(s: &str) -> Vec<u8> {
    let mut out = Vec::new();
    for ch in s.chars() {
        match ch {
            ' ' => out.extend_from_slice(&[0x81, 0x40]),
            '(' => out.extend_from_slice(&[0x81, 0x69]),
            ')' => out.extend_from_slice(&[0x81, 0x6A]),
            ':' => out.extend_from_slice(&[0x81, 0x46]),
            '0'..='9' => out.extend_from_slice(&[0x82, 0x4F + (ch as u8 - b'0')]),
            'A'..='Z' => out.extend_from_slice(&[0x82, 0x60 + (ch as u8 - b'A')]),
            'a'..='z' => out.extend_from_slice(&[0x82, 0x81 + (ch as u8 - b'a')]),
            _ => out.extend_from_slice(&[0x81, 0x40]),
        }
    }
    out
}

/// Builds a valid 964-byte PS2 `icon.sys` header matching `MenuSave_BuildIconSys` in `tk_save.c`
/// with proper full-width Shift-JIS title encoding.
pub fn build_default_icon_sys(slot: u8, secs: i32, region: &SaveRegion) -> Vec<u8> {
    let mut buf = vec![0u8; 964];
    buf[0..4].copy_from_slice(b"PS2D");
    buf[6..8].copy_from_slice(&0x0020u16.to_le_bytes()); // newline offset (16 full-width chars)
    buf[12..16].copy_from_slice(&0x0000_0060u32.to_le_bytes()); // transparency

    let hours = (secs.max(0) / 3600).min(999);
    let mins = (secs.max(0) / 60) % 60;
    let title = format!("FINAL FANTASY X ({:02}) {:3}:{:02}", slot + 1, hours, mins);
    let tb = ascii_to_fullwidth_sjis(&title);
    let n = tb.len().min(66);
    buf[0xC0..0xC0 + n].copy_from_slice(&tb[..n]);

    let icon_name = region.icon_file_name(slot);
    let ib = icon_name.as_bytes();
    let in_len = ib.len().min(63);
    buf[0x104..0x104 + in_len].copy_from_slice(&ib[..in_len]);
    buf[0x144..0x144 + in_len].copy_from_slice(&ib[..in_len]);
    buf[0x184..0x184 + in_len].copy_from_slice(&ib[..in_len]);
    buf
}

pub fn find_slot_in_card_dir(card_root: &Path, slot: Option<u8>) -> Result<CardDirSlotInfo> {
    let saves = list_card_dir_saves(card_root)?;
    if saves.is_empty() {
        return Err(anyhow!(
            "No FFX saves found in card folder {}",
            card_root.display()
        ));
    }
    if let Some(s) = slot {
        saves
            .into_iter()
            .find(|info| info.slot_index == s)
            .ok_or_else(|| anyhow!("Slot {} not found in {}", s, card_root.display()))
    } else {
        Ok(saves.into_iter().next().unwrap())
    }
}
