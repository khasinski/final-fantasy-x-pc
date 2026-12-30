//! `.psu` files: one save folder of a PS2 memory card, as uLaunchELF and most save sites write it.
//! Entries of 512 bytes (mode, length, name) are followed by the file's data, padded to 1024.

use crate::save::SAVE_FILE_SIZE;
use anyhow::{bail, Context, Result};
use std::path::Path;

const ENTRY: usize = 512;
const MODE_DIR: u16 = 0x20;

pub fn is_psu(path: &Path) -> bool {
    path.extension().is_some_and(|e| e.eq_ignore_ascii_case("psu"))
}

fn name(entry: &[u8]) -> String {
    let bytes = &entry[0x40..0x60];
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end]).into_owned()
}

/// The folder's name and the place of the save within the file.
pub fn find_save(data: &[u8]) -> Result<(String, usize)> {
    if data.len() < ENTRY {
        bail!("not a .psu file");
    }
    let folder = name(&data[..ENTRY]);
    let count = u32::from_le_bytes(data[4..8].try_into()?);
    let mut at = ENTRY;
    for _ in 0..count {
        let Some(entry) = data.get(at..at + ENTRY) else {
            break;
        };
        at += ENTRY;
        if u16::from_le_bytes([entry[0], entry[1]]) & MODE_DIR != 0 {
            continue;
        }
        let size = u32::from_le_bytes(entry[4..8].try_into()?) as usize;
        if size == SAVE_FILE_SIZE && name(entry) == folder && data.len() >= at + size {
            return Ok((folder, at));
        }
        at += size.div_ceil(1024) * 1024;
    }
    bail!("no Final Fantasy X save in this .psu file")
}

pub fn read(path: &Path) -> Result<Vec<u8>> {
    let data = std::fs::read(path).with_context(|| format!("Failed to read {}", path.display()))?;
    let (_, at) = find_save(&data)?;
    Ok(data[at..at + SAVE_FILE_SIZE].to_vec())
}

/// Replaces the save in an existing file. Everything else in it stays.
pub fn write(path: &Path, save: &[u8]) -> Result<()> {
    let mut data = std::fs::read(path).with_context(|| format!("Failed to read {}", path.display()))?;
    let (_, at) = find_save(&data)?;
    data[at..at + SAVE_FILE_SIZE].copy_from_slice(save);
    std::fs::write(path, data).with_context(|| format!("Failed to write {}", path.display()))
}

#[cfg(test)]
pub(crate) fn sample(folder: &str, save: &[u8]) -> Vec<u8> {
    let entry = |mode: u16, size: usize, name: &str| {
        let mut e = vec![0u8; ENTRY];
        e[..2].copy_from_slice(&mode.to_le_bytes());
        e[4..8].copy_from_slice(&(size as u32).to_le_bytes());
        e[0x40..0x40 + name.len()].copy_from_slice(name.as_bytes());
        e
    };
    let mut out = entry(0x8427, 4, folder);
    out.extend(entry(0x8427, 0, "."));
    out.extend(entry(0x8427, 0, ".."));
    out.extend(entry(0x8497, 964, "icon.sys"));
    out.extend(vec![7u8; 1024]);
    out.extend(entry(0x8497, save.len(), folder));
    out.extend(save);
    out.resize(out.len().div_ceil(1024) * 1024 + 512, 0);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_the_save_after_other_files() {
        let save = vec![5u8; SAVE_FILE_SIZE];
        let data = sample("BESCES-50490FF090600", &save);
        let (folder, at) = find_save(&data).unwrap();
        assert_eq!(folder, "BESCES-50490FF090600");
        assert_eq!(&data[at..at + SAVE_FILE_SIZE], &save[..]);
        assert!(find_save(&data[..2000]).is_err());
        assert!(find_save(&[]).is_err());
    }
}
