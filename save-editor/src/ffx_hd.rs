//! Final Fantasy X HD Remaster PC (`ffx_000`..`ffx_200`) save file reader & writer.
//!
//! FFX HD Remaster PC saves share the exact same 0x64F8-byte `SaveFile` (`SaveSummary` + `SaveData`)
//! layout and `TkCalcCrc16` checksum as PS2 PAL/International saves, followed by an optional
//! 0x430-byte PC extension trailer (total 0x6928 = 26,920 bytes on Steam).

use crate::psu;
use crate::save::{FfxSave, SAVE_FILE_SIZE};
use anyhow::{bail, Context, Result};
use std::fs;
use std::path::Path;

pub const FFX_HD_PC_SIZE: usize = 0x6928; // 26,920 bytes

pub fn is_ffx_hd_or_raw_save(path: &Path) -> bool {
    if !path.is_file() {
        return false;
    }
    if let Ok(meta) = fs::metadata(path) {
        let len = meta.len() as usize;
        return len == SAVE_FILE_SIZE || len == FFX_HD_PC_SIZE || len == 0x6900;
    }
    false
}

pub fn read_hd_or_raw_save(path: &Path) -> Result<FfxSave> {
    if psu::is_psu(path) {
        return FfxSave::from_bytes(&psu::read(path)?);
    }
    let bytes =
        fs::read(path).with_context(|| format!("Failed to read {}", path.display()))?;
    if bytes.len() < SAVE_FILE_SIZE {
        bail!(
            "{} is too small ({} bytes) to be an FFX save",
            path.display(),
            bytes.len()
        );
    }
    FfxSave::from_bytes(&bytes)
}

pub fn write_hd_save(path: &Path, save: &mut FfxSave) -> Result<()> {
    let bytes = save.to_hd_bytes();
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)?;
        }
    }
    fs::write(path, &bytes).with_context(|| format!("Failed to write {}", path.display()))
}

pub fn write_raw_save(path: &Path, save: &mut FfxSave) -> Result<()> {
    let bytes = save.to_ps2_bytes();
    if psu::is_psu(path) {
        return psu::write(path, &bytes);
    }
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)?;
        }
    }
    fs::write(path, &bytes).with_context(|| format!("Failed to write {}", path.display()))
}
