//! PlayStation 2 8 MB Memory Card (`.ps2`) FAT filesystem reader & writer.
//! Supports both standard PCSX2 ECC images (8,650,752 bytes = 16,384 pages x 528 bytes)
//! and raw non-ECC images (8,388,608 bytes = 16,384 pages x 512 bytes).

use crate::card_dir::build_default_icon_sys;
use crate::save::{FfxSave, SaveRegion, SAVE_FILE_SIZE};
use anyhow::{anyhow, bail, Context, Result};
use std::fs;
use std::path::Path;

const PS2_MC_MAGIC: &[u8; 28] = b"Sony PS2 Memory Card Format ";
const PAGE_DATA_SIZE: usize = 512;
const PAGE_ECC_SIZE: usize = 16;
const PAGE_STRIDE_ECC: usize = PAGE_DATA_SIZE + PAGE_ECC_SIZE; // 528
const STANDARD_ECC_CARD_SIZE: usize = 16384 * PAGE_STRIDE_ECC; // 8,650,752
const STANDARD_RAW_CARD_SIZE: usize = 16384 * PAGE_DATA_SIZE; // 8,388,608

const FAT_ALLOC_BIT: u32 = 0x8000_0000;
const FAT_END_OF_CHAIN: u32 = 0xFFFF_FFFF;
const FAT_FREE: u32 = 0x7FFF_FFFF;

const MODE_READ: u16 = 0x0001;
const MODE_WRITE: u16 = 0x0002;
const MODE_EXEC: u16 = 0x0004;
const MODE_FILE: u16 = 0x0010;
const MODE_DIR: u16 = 0x0020;
const MODE_EXISTS: u16 = 0x8000;
const MODE_PS2: u16 = 0x0400;
const MODE_CLOSED: u16 = 0x0080;

#[derive(Debug, Clone)]
pub struct Ps2SaveSlotInfo {
    pub dir_name: String,
    pub file_name: String,
    pub region: SaveRegion,
    pub slot_index: u8,
    pub size: usize,
    pub start_cluster: u32,
}

#[derive(Debug, Clone)]
pub struct Ps2MemCard {
    data: Vec<u8>,
    has_ecc: bool,
    page_len: usize,
    pages_per_cluster: usize,
    clusters_per_card: u32,
    alloc_offset: u32,
    alloc_end: u32,
    rootdir_cluster: u32,
    ifc_list: [u32; 32],
}

impl Ps2MemCard {
    pub fn open(path: &Path) -> Result<Self> {
        let data = fs::read(path).with_context(|| format!("Failed to read {}", path.display()))?;
        Self::from_bytes(data)
    }

    pub fn from_bytes(data: Vec<u8>) -> Result<Self> {
        let has_ecc = if data.len() == STANDARD_ECC_CARD_SIZE {
            true
        } else if data.len() == STANDARD_RAW_CARD_SIZE {
            false
        } else {
            bail!(
                "Unsupported .ps2 memory card size: {} bytes (expected {} ECC or {} raw)",
                data.len(),
                STANDARD_ECC_CARD_SIZE,
                STANDARD_RAW_CARD_SIZE
            );
        };

        if &data[..28] != PS2_MC_MAGIC {
            bail!("Invalid PS2 memory card superblock magic");
        }

        let page_len = u16::from_le_bytes([data[40], data[41]]) as usize;
        let pages_per_cluster = u16::from_le_bytes([data[42], data[43]]) as usize;
        let clusters_per_card = u32::from_le_bytes(data[48..52].try_into().unwrap());
        let alloc_offset = u32::from_le_bytes(data[52..56].try_into().unwrap());
        let alloc_end = u32::from_le_bytes(data[56..60].try_into().unwrap());
        let rootdir_cluster = u32::from_le_bytes(data[60..64].try_into().unwrap());
        let mut ifc_list = [0u32; 32];
        for i in 0..32 {
            let off = 80 + i * 4;
            ifc_list[i] = u32::from_le_bytes(data[off..off + 4].try_into().unwrap());
        }

        if page_len != PAGE_DATA_SIZE || pages_per_cluster == 0 {
            bail!(
                "Unsupported PS2 card geometry: page_len={}, ppc={}",
                page_len,
                pages_per_cluster
            );
        }

        Ok(Self {
            data,
            has_ecc,
            page_len,
            pages_per_cluster,
            clusters_per_card,
            alloc_offset,
            alloc_end,
            rootdir_cluster,
            ifc_list,
        })
    }

    pub fn save(&self, path: &Path) -> Result<()> {
        fs::write(path, &self.data)
            .with_context(|| format!("Failed to write {}", path.display()))
    }

    pub fn as_bytes(&self) -> &[u8] {
        &self.data
    }

    fn page_stride(&self) -> usize {
        if self.has_ecc {
            PAGE_STRIDE_ECC
        } else {
            PAGE_DATA_SIZE
        }
    }

    fn cluster_size(&self) -> usize {
        self.page_len * self.pages_per_cluster
    }

    fn read_page(&self, page: usize) -> &[u8] {
        let off = page * self.page_stride();
        &self.data[off..off + self.page_len]
    }

    fn write_page(&mut self, page: usize, src: &[u8]) {
        let stride = self.page_stride();
        let off = page * stride;
        self.data[off..off + self.page_len].copy_from_slice(&src[..self.page_len]);
        if self.has_ecc {
            let ecc = compute_ps2_page_ecc(&src[..self.page_len]);
            self.data[off + self.page_len..off + self.page_len + PAGE_ECC_SIZE]
                .copy_from_slice(&ecc);
        }
    }

    fn read_cluster(&self, abs_cluster: u32) -> Vec<u8> {
        let mut out = Vec::with_capacity(self.cluster_size());
        let first_page = abs_cluster as usize * self.pages_per_cluster;
        for i in 0..self.pages_per_cluster {
            out.extend_from_slice(self.read_page(first_page + i));
        }
        out
    }

    fn write_cluster(&mut self, abs_cluster: u32, buf: &[u8]) {
        let first_page = abs_cluster as usize * self.pages_per_cluster;
        for i in 0..self.pages_per_cluster {
            let start = i * self.page_len;
            let mut page_buf = [0u8; PAGE_DATA_SIZE];
            let copy_len = buf.len().saturating_sub(start).min(self.page_len);
            if copy_len > 0 {
                page_buf[..copy_len].copy_from_slice(&buf[start..start + copy_len]);
            }
            self.write_page(first_page + i, &page_buf);
        }
    }

    fn fat_location(&self, cluster: u32) -> Result<(u32, usize)> {
        let fat_entries_per_cluster = self.cluster_size() / 4; // 256
        let fat_offset = (cluster as usize) % fat_entries_per_cluster;
        let indirect_idx = ((cluster as usize) / fat_entries_per_cluster) % fat_entries_per_cluster;
        let dbl_idx = (cluster as usize) / (fat_entries_per_cluster * fat_entries_per_cluster);
        if dbl_idx >= 32 {
            bail!("Cluster {} out of indirect FAT range", cluster);
        }
        let ifc_cluster = self.ifc_list[dbl_idx];
        let ifc = self.read_cluster(ifc_cluster);
        let fat_cluster = u32::from_le_bytes(
            ifc[indirect_idx * 4..indirect_idx * 4 + 4]
                .try_into()
                .unwrap(),
        );
        Ok((fat_cluster, fat_offset))
    }

    fn get_fat(&self, cluster: u32) -> Result<u32> {
        let (fat_cluster, fat_offset) = self.fat_location(cluster)?;
        let fat_data = self.read_cluster(fat_cluster);
        Ok(u32::from_le_bytes(
            fat_data[fat_offset * 4..fat_offset * 4 + 4]
                .try_into()
                .unwrap(),
        ))
    }

    fn set_fat(&mut self, cluster: u32, value: u32) -> Result<()> {
        let (fat_cluster, fat_offset) = self.fat_location(cluster)?;
        let mut fat_data = self.read_cluster(fat_cluster);
        fat_data[fat_offset * 4..fat_offset * 4 + 4].copy_from_slice(&value.to_le_bytes());
        self.write_cluster(fat_cluster, &fat_data);
        Ok(())
    }

    fn read_chain(&self, start_cluster: u32, length: usize) -> Result<Vec<u8>> {
        let mut out = Vec::with_capacity(length);
        let mut cur = start_cluster;
        let max_steps = self.clusters_per_card as usize;
        for _ in 0..max_steps {
            if out.len() >= length || cur == FAT_END_OF_CHAIN {
                break;
            }
            out.extend_from_slice(&self.read_cluster(self.alloc_offset + cur));
            let nxt = self.get_fat(cur)?;
            if (nxt & FAT_ALLOC_BIT) == 0 || nxt == FAT_END_OF_CHAIN {
                break;
            }
            cur = nxt & !FAT_ALLOC_BIT;
        }
        out.truncate(length);
        Ok(out)
    }

    fn write_chain_in_place(&mut self, start_cluster: u32, data: &[u8]) -> Result<()> {
        let csz = self.cluster_size();
        let mut cur = start_cluster;
        let mut offset = 0usize;
        while offset < data.len() {
            let end = (offset + csz).min(data.len());
            self.write_cluster(self.alloc_offset + cur, &data[offset..end]);
            offset = end;
            if offset < data.len() {
                let nxt = self.get_fat(cur)?;
                if (nxt & FAT_ALLOC_BIT) == 0 || nxt == FAT_END_OF_CHAIN {
                    bail!("Cluster chain shorter than data length ({} bytes)", data.len());
                }
                cur = nxt & !FAT_ALLOC_BIT;
            }
        }
        Ok(())
    }

    fn alloc_clusters(&mut self, count: usize) -> Result<Vec<u32>> {
        let mut free = Vec::with_capacity(count);
        for c in 0..self.alloc_end {
            let entry = self.get_fat(c)?;
            if (entry & FAT_ALLOC_BIT) == 0 {
                free.push(c);
                if free.len() == count {
                    break;
                }
            }
        }
        if free.len() < count {
            bail!(
                "Not enough free space on PS2 memory card (need {} clusters, found {})",
                count,
                free.len()
            );
        }
        for i in 0..free.len() {
            let val = if i + 1 < free.len() {
                free[i + 1] | FAT_ALLOC_BIT
            } else {
                FAT_END_OF_CHAIN
            };
            self.set_fat(free[i], val)?;
        }
        Ok(free)
    }

    fn write_new_file_data(&mut self, data: &[u8]) -> Result<u32> {
        let csz = self.cluster_size();
        let needed = (data.len() + csz - 1) / csz;
        let clusters = self.alloc_clusters(needed.max(1))?;
        for (i, &c) in clusters.iter().enumerate() {
            let start = i * csz;
            let end = (start + csz).min(data.len());
            if start < data.len() {
                self.write_cluster(self.alloc_offset + c, &data[start..end]);
            } else {
                self.write_cluster(self.alloc_offset + c, &[]);
            }
        }
        Ok(clusters[0])
    }

    fn read_dir_entries(&self, start_cluster: u32, known_count: Option<usize>) -> Result<Vec<Vec<u8>>> {
        let total = match known_count {
            Some(n) => n,
            None => {
                let first = self.read_cluster(self.alloc_offset + start_cluster);
                u32::from_le_bytes(first[4..8].try_into().unwrap()) as usize
            }
        };
        let bytes = self.read_chain(start_cluster, total * 512)?;
        Ok(bytes.chunks_exact(512).map(|c| c.to_vec()).collect())
    }

    pub fn list_ffx_saves(&self) -> Result<Vec<Ps2SaveSlotInfo>> {
        let root_entries = self.read_dir_entries(self.rootdir_cluster, None)?;
        let mut results = Vec::new();
        for ent in root_entries {
            let mode = u16::from_le_bytes([ent[0], ent[1]]);
            if (mode & MODE_EXISTS) == 0 || (mode & MODE_DIR) == 0 {
                continue;
            }
            let dir_name = read_cstr(&ent[0x40..0x60]);
            if dir_name == "." || dir_name == ".." {
                continue;
            }
            let dir_len = u32::from_le_bytes(ent[4..8].try_into().unwrap()) as usize;
            let dir_cluster = u32::from_le_bytes(ent[16..20].try_into().unwrap());
            let sub_entries = self.read_dir_entries(dir_cluster, Some(dir_len))?;
            for sub in sub_entries {
                let sm = u16::from_le_bytes([sub[0], sub[1]]);
                if (sm & MODE_EXISTS) == 0 || (sm & MODE_FILE) == 0 {
                    continue;
                }
                let size = u32::from_le_bytes(sub[4..8].try_into().unwrap()) as usize;
                let file_cluster = u32::from_le_bytes(sub[16..20].try_into().unwrap());
                let file_name = read_cstr(&sub[0x40..0x60]);
                if size == SAVE_FILE_SIZE {
                    let slot_index = parse_slot_from_name(&dir_name).unwrap_or(0);
                    results.push(Ps2SaveSlotInfo {
                        region: SaveRegion::from_dir_name(&dir_name),
                        dir_name: dir_name.clone(),
                        file_name,
                        slot_index,
                        size,
                        start_cluster: file_cluster,
                    });
                }
            }
        }
        results.sort_by(|a, b| a.dir_name.cmp(&b.dir_name));
        Ok(results)
    }

    pub fn read_ffx_save(&self, dir_name: &str) -> Result<FfxSave> {
        let saves = self.list_ffx_saves()?;
        let info = saves
            .iter()
            .find(|s| s.dir_name == dir_name)
            .ok_or_else(|| anyhow!("Save '{}' not found on PS2 memory card", dir_name))?;
        let bytes = self.read_chain(info.start_cluster, info.size)?;
        FfxSave::from_bytes(&bytes)
    }

    /// Updates an existing FFX save on the memory card in-place, or creates a new
    /// FFX save directory + `icon.sys` + save data file if not yet present.
    pub fn write_ffx_save(
        &mut self,
        region: SaveRegion,
        slot: u8,
        save: &mut FfxSave,
    ) -> Result<String> {
        let dir_name = region.save_dir_name(slot);
        save.set_slot(slot);
        let bytes = save.to_ps2_bytes();

        let existing = self.list_ffx_saves()?;
        if let Some(info) = existing.iter().find(|s| s.dir_name == dir_name) {
            self.write_chain_in_place(info.start_cluster, &bytes)?;
            return Ok(dir_name);
        }

        // Create new directory with '.', '..', 'icon.sys', and save file
        let icon_sys = build_default_icon_sys(slot, save.play_seconds(), &region);
        let icon_sys_cluster = self.write_new_file_data(&icon_sys)?;
        let save_cluster = self.write_new_file_data(&bytes)?;

        // Allocate directory entries (4 entries = 2048 bytes = 2 clusters)
        let dir_clusters = self.alloc_clusters(2)?;
        let dir_start = dir_clusters[0];

        // The place in the root directory: that of a deleted entry, or a new one at the end
        let mut root_entries = self.read_dir_entries(self.rootdir_cluster, None)?;
        let root_index = root_entries
            .iter()
            .skip(2)
            .position(|e| (u16::from_le_bytes([e[0], e[1]]) & MODE_EXISTS) == 0)
            .map_or(root_entries.len(), |i| i + 2);

        let mut dir_buf = vec![0u8; 4 * 512];
        // Entry 0: '.'
        fill_dir_entry(
            &mut dir_buf[0..512],
            MODE_EXISTS | MODE_DIR | MODE_PS2 | MODE_READ | MODE_WRITE | MODE_EXEC,
            0,
            self.rootdir_cluster,
            ".",
        );
        // The console finds the folder's entry in its parent through this number, for example when the game adds a
        // file to the folder.
        dir_buf[20..24].copy_from_slice(&(root_index as u32).to_le_bytes());
        // Entry 1: '..'
        fill_dir_entry(
            &mut dir_buf[512..1024],
            MODE_EXISTS | MODE_DIR | MODE_PS2 | MODE_READ | MODE_WRITE | MODE_EXEC,
            0,
            0,
            "..",
        );
        // Entry 2: 'icon.sys'
        fill_dir_entry(
            &mut dir_buf[1024..1536],
            MODE_EXISTS | MODE_FILE | MODE_PS2 | MODE_CLOSED | MODE_READ | MODE_WRITE | MODE_EXEC,
            icon_sys.len() as u32,
            icon_sys_cluster,
            "icon.sys",
        );
        // Entry 3: save file
        fill_dir_entry(
            &mut dir_buf[1536..2048],
            MODE_EXISTS | MODE_FILE | MODE_PS2 | MODE_CLOSED | MODE_READ | MODE_WRITE | MODE_EXEC,
            bytes.len() as u32,
            save_cluster,
            &dir_name,
        );
        self.write_chain_in_place(dir_start, &dir_buf)?;

        // Append directory entry to root directory
        let mut new_ent = vec![0u8; 512];
        fill_dir_entry(
            &mut new_ent,
            MODE_EXISTS | MODE_DIR | MODE_PS2 | MODE_READ | MODE_WRITE | MODE_EXEC,
            4,
            dir_start,
            &dir_name,
        );

        if root_index < root_entries.len() {
            root_entries[root_index] = new_ent;
            let flat: Vec<u8> = root_entries.into_iter().flatten().collect();
            self.write_chain_in_place(self.rootdir_cluster, &flat)?;
        } else {
            let new_count = root_entries.len() + 1;
            root_entries[0][4..8].copy_from_slice(&(new_count as u32).to_le_bytes());
            root_entries.push(new_ent);
            let flat: Vec<u8> = root_entries.into_iter().flatten().collect();
            // Ensure root dir chain has enough clusters
            let csz = self.cluster_size();
            let needed_clusters = (flat.len() + csz - 1) / csz;
            let mut chain = vec![self.rootdir_cluster];
            let mut cur = self.rootdir_cluster;
            loop {
                let nxt = self.get_fat(cur)?;
                if (nxt & FAT_ALLOC_BIT) == 0 || nxt == FAT_END_OF_CHAIN {
                    break;
                }
                cur = nxt & !FAT_ALLOC_BIT;
                chain.push(cur);
            }
            if needed_clusters > chain.len() {
                let extra = self.alloc_clusters(needed_clusters - chain.len())?;
                self.set_fat(*chain.last().unwrap(), extra[0] | FAT_ALLOC_BIT)?;
            }
            self.write_chain_in_place(self.rootdir_cluster, &flat)?;
        }

        // Keep FAT_FREE constant referenced so clippy stays clean
        let _ = FAT_FREE;
        Ok(dir_name)
    }
}

fn fill_dir_entry(dst: &mut [u8], mode: u16, length: u32, cluster: u32, name: &str) {
    dst.fill(0);
    dst[0..2].copy_from_slice(&mode.to_le_bytes());
    dst[4..8].copy_from_slice(&length.to_le_bytes());
    dst[16..20].copy_from_slice(&cluster.to_le_bytes());
    let now = console_time();
    dst[8..16].copy_from_slice(&now); // created
    dst[24..32].copy_from_slice(&now); // modified
    let nb = name.as_bytes();
    let n = nb.len().min(31);
    dst[0x40..0x40 + n].copy_from_slice(&nb[..n]);
}

fn read_cstr(buf: &[u8]) -> String {
    let end = buf.iter().position(|&b| b == 0).unwrap_or(buf.len());
    String::from_utf8_lossy(&buf[..end]).into_owned()
}

fn parse_slot_from_name(dir_name: &str) -> Option<u8> {
    if dir_name.len() >= 2 {
        dir_name[dir_name.len() - 2..].parse::<u8>().ok()
    } else {
        None
    }
}

/// The time as the console writes it: second, minute, hour, day, month, year, in Japan's time zone.
fn console_time() -> [u8; 8] {
    let unix = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs());
    let t = unix + 9 * 3600;
    // Days to a date, with years that begin in March (Howard Hinnant's civil_from_days)
    let z = t / 86400 + 719_468;
    let (era, doe) = (z / 146_097, z % 146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = (yoe + era * 400 + u64::from(month <= 2)) as u16;
    let [low, high] = year.to_le_bytes();
    [0, (t % 60) as u8, (t / 60 % 60) as u8, (t / 3600 % 24) as u8, day as u8, month as u8, low, high]
}

/// The error correction of the PS2 memory card: 3 bytes for each 128 of the page, then 4 zero bytes. The console refuses
/// pages where it is wrong.
fn compute_ps2_page_ecc(page: &[u8]) -> [u8; PAGE_ECC_SIZE] {
    let mut ecc = [0u8; PAGE_ECC_SIZE];
    for (chunk, out) in page.chunks_exact(128).zip(ecc.chunks_exact_mut(3)) {
        out.copy_from_slice(&hamming_128(chunk));
    }
    ecc
}

fn hamming_128(data: &[u8]) -> [u8; 3] {
    const COLUMNS: [u8; 7] = [0x55, 0x33, 0x0F, 0x00, 0xAA, 0xCC, 0xF0];
    let (mut column, mut line0, mut line1) = (0x77u8, 0x7Fu8, 0x7Fu8);
    for (i, &b) in data.iter().enumerate() {
        for (bit, mask) in COLUMNS.iter().enumerate() {
            column ^= ((b & mask).count_ones() as u8 & 1) << bit;
        }
        if b.count_ones() & 1 != 0 {
            line0 ^= !(i as u8);
            line1 ^= i as u8;
        }
    }
    [column, line0 & 0x7F, line1 & 0x7F]
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A formatted, empty card as the console leaves it: superblock, FAT and a root directory of "." and "..".
    fn blank() -> Ps2MemCard {
        let mut data = vec![0xFFu8; STANDARD_ECC_CARD_SIZE];
        let mut block = [0xFFu8; 512];
        block[..28].copy_from_slice(PS2_MC_MAGIC);
        block[40..44].copy_from_slice(&[0, 2, 2, 0]); // 512 bytes in a page, 2 pages in a cluster
        for (i, v) in [8192u32, 41, 8135, 0].iter().enumerate() {
            block[48 + i * 4..52 + i * 4].copy_from_slice(&v.to_le_bytes());
        }
        block[80..208].fill(0);
        block[80..84].copy_from_slice(&8u32.to_le_bytes());
        data[..512].copy_from_slice(&block);
        let mut card = Ps2MemCard::from_bytes(data).unwrap();
        card.write_page(0, &block);
        let list: Vec<u8> = (0..256u32).flat_map(|i| if i < 32 { 9 + i } else { u32::MAX }.to_le_bytes()).collect();
        card.write_cluster(8, &list);
        for i in 0..32 {
            card.write_cluster(9 + i, &FAT_FREE.to_le_bytes().repeat(256));
        }
        card.set_fat(0, FAT_END_OF_CHAIN).unwrap();
        let mut root = vec![0u8; 1024];
        fill_dir_entry(&mut root[..512], 0x8427, 2, 0, ".");
        fill_dir_entry(&mut root[512..], 0xA426, 0, 0, "..");
        card.write_cluster(41, &root);
        card
    }

    #[test]
    fn error_correction_matches_a_real_card() {
        assert_eq!(hamming_128(&[0xFF; 128]), [0x77, 0x7F, 0x7F]);
        assert_eq!(hamming_128(&[0; 128]), [0x77, 0x7F, 0x7F]);
        let mut one = [0u8; 128];
        one[5] = 1;
        assert_eq!(hamming_128(&one), [0x70, 0x05, 0x7A]);
        let mut root = [0u8; 128]; // "." of the root directory of a card that a console formatted
        for (i, b) in [(0, 0x27), (1, 0x84), (4, 0x04), (9, 0x35), (10, 0x23), (11, 0x05), (12, 0x0F), (13, 0x0C), (14, 0xEA), (15, 0x07), (25, 0x1A), (26, 0x19), (27, 0x06), (28, 0x0F), (29, 0x0C), (30, 0xEA), (31, 0x07), (64, 0x2E)] {
            root[i] = b;
        }
        assert_eq!(hamming_128(&root), [0x44, 0x72, 0x72]);
    }

    #[test]
    fn folders_know_their_place_in_the_root() {
        let mut card = blank();
        let mut save = FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap();
        for slot in 0..3 {
            card.write_ffx_save(SaveRegion::Pal, slot, &mut save).unwrap();
        }
        let root = card.read_dir_entries(0, None).unwrap();
        assert_eq!(root.len(), 5);
        // Delete the second save as the console does, and add another in its place.
        let mut entry = root[3].clone();
        entry[1] &= 0x7F;
        let flat: Vec<u8> = root.iter().enumerate().flat_map(|(i, e)| if i == 3 { &entry } else { e }.clone()).collect();
        card.write_chain_in_place(0, &flat).unwrap();
        card.write_ffx_save(SaveRegion::Pal, 7, &mut save).unwrap();
        let root = card.read_dir_entries(0, None).unwrap();
        assert_eq!(root.len(), 5);
        assert_eq!(read_cstr(&root[3][0x40..0x60]), "BESCES-50490FF090607");
        for (i, entry) in root.iter().enumerate().skip(2) {
            let u32_at = |e: &[u8], at: usize| u32::from_le_bytes(e[at..at + 4].try_into().unwrap());
            let inside = card.read_dir_entries(u32_at(entry, 16), Some(4)).unwrap();
            assert_eq!(read_cstr(&inside[0][0x40..0x60]), ".");
            assert_eq!([4, 16, 20].map(|at| u32_at(&inside[0], at)), [0, 0, i as u32]);
            assert!((1..=12).contains(&inside[2][13]) && inside[2][15] == 7, "date");
        }
        assert_eq!(card.list_ffx_saves().unwrap().len(), 3);
    }
}
