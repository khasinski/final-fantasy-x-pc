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

        let mut dir_buf = vec![0u8; 4 * 512];
        // Entry 0: '.'
        fill_dir_entry(
            &mut dir_buf[0..512],
            MODE_EXISTS | MODE_DIR | MODE_PS2 | MODE_READ | MODE_WRITE | MODE_EXEC,
            4,
            0,
            ".",
        );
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
            MODE_EXISTS | MODE_FILE | MODE_PS2 | MODE_READ | MODE_WRITE,
            icon_sys.len() as u32,
            icon_sys_cluster,
            "icon.sys",
        );
        // Entry 3: save file
        fill_dir_entry(
            &mut dir_buf[1536..2048],
            MODE_EXISTS | MODE_FILE | MODE_PS2 | MODE_READ | MODE_WRITE,
            bytes.len() as u32,
            save_cluster,
            &dir_name,
        );
        self.write_chain_in_place(dir_start, &dir_buf)?;

        // Append directory entry to root directory
        let mut root_entries = self.read_dir_entries(self.rootdir_cluster, None)?;
        let mut new_ent = vec![0u8; 512];
        fill_dir_entry(
            &mut new_ent,
            MODE_EXISTS | MODE_DIR | MODE_PS2 | MODE_READ | MODE_WRITE | MODE_EXEC,
            4,
            dir_start,
            &dir_name,
        );

        // Reuse any deleted slot in root dir, or append
        if let Some(slot_ent) = root_entries
            .iter_mut()
            .skip(2)
            .find(|e| (u16::from_le_bytes([e[0], e[1]]) & MODE_EXISTS) == 0)
        {
            *slot_ent = new_ent;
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

/// Standard PS2 NAND Memory Card Hamming ECC: 3 bytes per 128-byte chunk (12 bytes + 4 zero bytes).
fn compute_ps2_page_ecc(page: &[u8]) -> [u8; PAGE_ECC_SIZE] {
    let mut ecc = [0u8; PAGE_ECC_SIZE];
    for chunk in 0..4 {
        let slice = &page[chunk * 128..(chunk + 1) * 128];
        let (c, l0, l1) = hamming_128(slice);
        ecc[chunk * 3] = c;
        ecc[chunk * 3 + 1] = l0;
        ecc[chunk * 3 + 2] = l1;
    }
    ecc
}

fn hamming_128(data: &[u8]) -> (u8, u8, u8) {
    let mut cp: u8 = 0;
    let mut lp0: u8 = 0;
    let mut lp1: u8 = 0;
    for (i, &b) in data.iter().enumerate() {
        let p = (b.count_ones() & 1) as u8;
        // Column parity bits
        let mut col = 0u8;
        if ((b & 0xAA).count_ones() & 1) != 0 { col |= 0x01; }
        if ((b & 0x55).count_ones() & 1) != 0 { col |= 0x02; }
        if ((b & 0xCC).count_ones() & 1) != 0 { col |= 0x04; }
        if ((b & 0x33).count_ones() & 1) != 0 { col |= 0x08; }
        if ((b & 0xF0).count_ones() & 1) != 0 { col |= 0x10; }
        if ((b & 0x0F).count_ones() & 1) != 0 { col |= 0x20; }
        cp ^= col;
        if p != 0 {
            lp0 ^= i as u8;
            lp1 ^= !(i as u8);
        }
    }
    (cp & 0x3F, lp0 & 0x7F, lp1 & 0x7F)
}
