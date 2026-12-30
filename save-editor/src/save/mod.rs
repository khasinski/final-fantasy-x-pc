//! Final Fantasy X SaveFile (0x64F8 = 25,848 bytes) parser, editor, and serializer.
//! Byte offsets are verified directly against `include/ffx/types_save.h` and `src/game/menu/tk/tk_save.c`.

pub mod gear;
pub mod grid;
pub mod names;
pub mod party;
pub mod tables;
pub mod text;

pub use names::{ABILITIES, AREAS, EVENTS, ITEMS, KEY_ITEMS};

use anyhow::{bail, Result};
use serde::{Deserialize, Serialize};

pub const SAVE_SUMMARY_SIZE: usize = 0x40;
pub const SAVE_DATA_SIZE: usize = 0x64B8;
pub const SAVE_FILE_SIZE: usize = SAVE_SUMMARY_SIZE + SAVE_DATA_SIZE; // 0x64F8 = 25,848 bytes

// Offsets inside SaveData (add SAVE_SUMMARY_SIZE = 0x40 for file offsets)
pub const OFF_LOCATION: usize = 0x0000;
pub const OFF_RESUME: usize = 0x00B8; // u16 entry, u16 event: where a loaded game goes on
pub const OFF_PLAY_SECONDS: usize = 0x00BC;
pub const OFF_SNAPSHOT: usize = 0x00C0; // the location again, with the entries as halfwords
pub const OFF_ALTERNATE_PORTRAIT: usize = 0x00D1;
pub const OFF_HAS_AREA_OVERRIDE: usize = 0x00D6;
pub const OFF_STORY_PROGRESS: usize = 0x0BEC; // eventVars.fields.storyProgress
pub const OFF_SPHERE_GRID: usize = 0x21EC;
pub const OFF_MENU_OPTIONS: usize = 0x3D0C;
pub const OFF_ALBHED_FLAGS: usize = 0x3D10;
pub const OFF_BATTLE_COUNT: usize = 0x3D14;
pub const OFF_PARTY_GIL: usize = 0x3D48;
pub const OFF_PARTY_MEMBERS: usize = 0x3D58; // 20 bytes
pub const OFF_YOJIMBO_COMPAT: usize = 0x3DA4;
pub const OFF_YOJIMBO_TYPE: usize = 0x3DA8;
pub const OFF_TIDUS_OD_USES: usize = 0x3DAC;
pub const OFF_EVENT_FLAGS: usize = 0x3DCC; // 0x80 bytes
pub const OFF_ITEM_IDS: usize = 0x3ECC; // 256 * u16
pub const OFF_ITEM_COUNTS: usize = 0x40CC; // 256 * u8
pub const OFF_MONSTER_CAPTURES: usize = 0x420C; // 512 * u8
pub const OFF_KEY_ITEMS: usize = 0x448C; // 8 * u16
pub const OFF_EQUIPMENT: usize = 0x449C; // 200 * 0x16
pub const OFF_PARTY_SLOTS: usize = 0x55CC; // 18 * 0x94
pub const OFF_COMMAND_USE: usize = 0x6034; // 18 * 44
pub const OFF_NAMES: usize = 0x634C; // 18 * 20 bytes, NUL-terminated
pub const NAME_STRIDE: usize = 20;
pub const OFF_CHECKSUM: usize = 0x64B4; // u32

pub const PARTY_SLOT_STRIDE: usize = 0x94;
pub const PARTY_SLOT_COUNT: usize = 18;
pub const EQUIPMENT_STRIDE: usize = 0x16;
pub const EQUIPMENT_COUNT: usize = 200;
pub const ITEM_SLOT_COUNT: usize = 256;
pub const ITEM_BASE: u16 = 0x2000;
pub const ABILITY_BASE: u16 = 0x8000;
pub const ITEM_STACK_MAX: u8 = 99;
/// An unused item slot or ability place.
pub const SLOT_EMPTY: u16 = 0x00FF;
/// Bit of the first Al Bhed primer in the key item field.
const FIRST_PRIMER_KEY: usize = 4;

pub const CHARACTER_NAMES: [&str; 18] = [
    "Tidus",
    "Yuna",
    "Auron",
    "Kimahri",
    "Wakka",
    "Lulu",
    "Rikku",
    "Seymour",
    "Valefor",
    "Ifrit",
    "Ixion",
    "Shiva",
    "Bahamut",
    "Anima",
    "Yojimbo",
    "Cindy (Magus)",
    "Sandy (Magus)",
    "Mindy (Magus)",
];

pub const STAT_NAMES: [&str; 8] = [
    "Strength",
    "Defense",
    "Magic",
    "Magic Def",
    "Agility",
    "Luck",
    "Evasion",
    "Accuracy",
];

pub const OVERDRIVE_MODES: [&str; 17] = [
    "Stoic",
    "Warrior",
    "Healer",
    "Comrade",
    "Slayer",
    "Victor",
    "Tactician",
    "Hero",
    "Ally",
    "Daredevil",
    "Loner",
    "Coward",
    "Dancer",
    "Avenger",
    "Rook",
    "Sufferer",
    "Victim",
];

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum SaveRegion {
    Pal,
    Usa,
    JpIntl,
    Jp,
    KoreaIntl,
}

impl SaveRegion {
    pub fn product_code(&self) -> &'static str {
        match self {
            SaveRegion::Pal => "BESCES-50490",
            SaveRegion::Usa => "BASLUS-20312",
            SaveRegion::JpIntl => "BISLPS-25088",
            SaveRegion::Jp => "BISLPS-25050",
            SaveRegion::KoreaIntl => "BISLPM-67513",
        }
    }

    pub fn from_dir_name(name: &str) -> Self {
        if name.starts_with("BASLUS-20312") {
            SaveRegion::Usa
        } else if name.starts_with("BISLPS-25088") {
            SaveRegion::JpIntl
        } else if name.starts_with("BISLPS-25050") {
            SaveRegion::Jp
        } else if name.starts_with("BISLPM-67513") {
            SaveRegion::KoreaIntl
        } else {
            SaveRegion::Pal
        }
    }

    pub fn parse_str(s: &str) -> Result<Self> {
        match s.to_ascii_lowercase().as_str() {
            "pal" | "eu" => Ok(SaveRegion::Pal),
            "usa" | "us" | "ntsc-u" => Ok(SaveRegion::Usa),
            "jp-intl" | "jpintl" | "int" => Ok(SaveRegion::JpIntl),
            "jp" | "ntsc-j" => Ok(SaveRegion::Jp),
            "intl" | "kr" | "korea" => Ok(SaveRegion::KoreaIntl),
            _ => bail!("Unknown region '{}'. Expected: pal, usa, jp-intl, jp, intl", s),
        }
    }

    pub fn save_dir_name(&self, slot: u8) -> String {
        format!("{}FF0906{:02}", self.product_code(), slot)
    }

    pub fn icon_file_name(&self, slot: u8) -> String {
        format!("010906{:02}.ico", slot)
    }
}

/// Exact FFX PS2 / HD Remaster CRC-16/CCITT checksum matching `TkCalcCrc16` in
/// `src/game/menu/tk/tk_hdd.c`:
/// Polynomial 0x1021, initial value 0xFFFF, bitwise inverted output, and the famous
/// original loop bound `j < 255` leaving `table[255] == 0`.
pub fn tk_calc_crc16(data: &[u8]) -> u16 {
    let mut table = [0u16; 256];
    for j in 0..255u16 {
        let mut value = j << 8;
        for _ in 0..8 {
            if (value & 0x8000) != 0 {
                value = (value << 1) ^ 0x1021;
            } else {
                value <<= 1;
            }
            table[j as usize] = value;
        }
    }
    let mut crc: u16 = 0xFFFF;
    for &b in data {
        let idx = (b ^ (crc >> 8) as u8) as usize;
        crc = table[idx] ^ (crc << 8);
    }
    !crc
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SaveLocation {
    pub event_id: u16,
    pub previous_event_id: u16,
    pub map: u16,
    pub previous_map: u16,
    pub map_param: u16,
    pub previous_map_param: u16,
    pub entry: u8,
    pub previous_entry: u8,
    pub area: u16,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PartyMember {
    pub id: usize,
    pub name: String,
    pub base_hp: i32,
    pub base_mp: i32,
    pub base_stats: [u8; 8],
    pub ap: i32,
    pub next_ap: i32,
    pub hp: i32,
    pub mp: i32,
    pub max_hp: i32,
    pub max_mp: i32,
    pub party_flags: u8,
    pub weapon_slot: u8,
    pub armor_slot: u8,
    pub stats: [u8; 8],
    pub overdrive_mode: u8,
    pub overdrive: u8,
    pub overdrive_max: u8,
    pub sphere_levels: u8,
    pub sphere_levels_used: u8,
    pub battles: i32,
    pub kills: i32,
    pub knockouts: i32,
    pub learned_mode_mask: i32,
}

impl PartyMember {
    pub fn in_party(&self) -> bool {
        (self.party_flags & 1) != 0
    }
    pub fn has_joined(&self) -> bool {
        (self.party_flags & 0x10) != 0
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct EquipmentSlot {
    pub index: usize,
    pub name_id: u16,
    pub occupied: u8,
    pub flags: u8,
    pub owner: u8,
    pub kind: u8, // 0 = weapon, 1 = armor
    pub equipped_by: u8,
    pub damage_formula: u8,
    pub attack_power: u8,
    pub crit_bonus: u8,
    pub slots: u8,
    pub model: u16,
    pub abilities: [u16; 4],
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ItemEntry {
    pub slot: usize,
    pub id: u16,
    pub count: u8,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SaveSnapshotJson {
    pub slot: u8,
    pub gil: i32,
    pub play_seconds: i32,
    pub battle_count: i32,
    pub al_bhed_flags: u32,
    pub story_progress: u16,
    pub location: SaveLocation,
    pub tidus_name: String,
    pub party: Vec<PartyMember>,
    pub items: Vec<ItemEntry>,
    pub equipment: Vec<EquipmentSlot>,
}

/// Complete FFX save image (exact 0x64F8 bytes) with optional HD Remaster trailing bytes.
#[derive(Debug, Clone)]
pub struct FfxSave {
    pub raw: Vec<u8>,       // Always exactly SAVE_FILE_SIZE (0x64F8) bytes
    pub hd_trailer: Vec<u8>, // Optional bytes beyond 0x64F8 from FFX HD PC saves
}

impl FfxSave {
    pub fn from_bytes(bytes: &[u8]) -> Result<Self> {
        if bytes.len() < SAVE_FILE_SIZE {
            bail!(
                "Save data too small: {} bytes (expected at least {} / 0x{:X})",
                bytes.len(),
                SAVE_FILE_SIZE,
                SAVE_FILE_SIZE
            );
        }
        Ok(Self {
            raw: bytes[..SAVE_FILE_SIZE].to_vec(),
            hd_trailer: bytes[SAVE_FILE_SIZE..].to_vec(),
        })
    }

    pub fn to_ps2_bytes(&mut self) -> Vec<u8> {
        self.sync_summary_and_checksum();
        self.raw.clone()
    }

    pub fn to_hd_bytes(&mut self) -> Vec<u8> {
        self.sync_summary_and_checksum();
        let mut out = self.raw.clone();
        if !self.hd_trailer.is_empty() {
            out.extend_from_slice(&self.hd_trailer);
        } else {
            // Standard Steam FFX HD Remaster save size is 0x6928 (26,920 bytes).
            out.resize(0x6928, 0);
        }
        out
    }

    fn rd_u16(&self, off: usize) -> u16 {
        u16::from_le_bytes([self.raw[off], self.raw[off + 1]])
    }
    fn wr_u16(&mut self, off: usize, v: u16) {
        self.raw[off..off + 2].copy_from_slice(&v.to_le_bytes());
    }
    fn rd_u32(&self, off: usize) -> u32 {
        u32::from_le_bytes(self.raw[off..off + 4].try_into().unwrap())
    }
    fn wr_u32(&mut self, off: usize, v: u32) {
        self.raw[off..off + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn rd_i32(&self, off: usize) -> i32 {
        i32::from_le_bytes(self.raw[off..off + 4].try_into().unwrap())
    }
    fn wr_i32(&mut self, off: usize, v: i32) {
        self.raw[off..off + 4].copy_from_slice(&v.to_le_bytes());
    }

    pub fn compute_crc16(&self) -> u16 {
        let mut body = self.raw[SAVE_SUMMARY_SIZE..SAVE_FILE_SIZE].to_vec();
        body[OFF_CHECKSUM..OFF_CHECKSUM + 4].fill(0);
        tk_calc_crc16(&body)
    }

    pub fn header_checksum(&self) -> u16 {
        self.rd_u16(0x1A)
    }

    pub fn body_checksum(&self) -> u32 {
        self.rd_u32(SAVE_SUMMARY_SIZE + OFF_CHECKSUM)
    }

    pub fn checksum_valid(&self) -> bool {
        let calc = self.compute_crc16();
        self.header_checksum() == calc && self.body_checksum() == calc as u32
    }

    pub fn sync_summary_and_checksum(&mut self) {
        // Strictly synchronize SaveSummary (0x00..0x40) with SaveData (0x40..0x64F8)
        // matching MenuSave_PackSave in src/game/menu/tk/tk_save.c.
        let secs = self.play_seconds();
        let gil = self.gil();
        let area = self.location().area;

        // Sync active/joined party list (up to 7 slots, 0xFF = SLOT_EMPTY)
        let mut party_list = [0xFFu8; 7];
        let mut pcount = 0usize;
        for i in 0..20 {
            let id = self.raw[SAVE_SUMMARY_SIZE + OFF_PARTY_MEMBERS + i];
            if id < 7 && (self.party_member(id as usize).party_flags & 1) != 0 {
                if !party_list[..pcount].contains(&id) && pcount < 7 {
                    party_list[pcount] = id;
                    pcount += 1;
                }
            }
        }
        // Then whoever has joined once and is away
        for id in 0..7u8 {
            let known = self.party_member(id as usize).party_flags & 0x11 != 0;
            if known && !party_list[..pcount].contains(&id) {
                party_list[pcount] = id;
                pcount += 1;
            }
        }
        if pcount > 0 {
            self.raw[0x05..0x0C].copy_from_slice(&party_list);
        }
        self.raw[0x0C..0x10].fill(0); // pad0C

        self.wr_i32(0x10, secs);
        self.wr_i32(0x14, gil);
        self.wr_u16(0x18, area);
        self.raw[0x1C] = 0; // b1C
        self.raw[0x1D] = 1; // SAVE_VERSION = 1
        self.raw[0x1E] = self.raw[SAVE_SUMMARY_SIZE + OFF_ALTERNATE_PORTRAIT];
        // Originating language flag: strictly mirror SaveMenu.options SAVE_OPTION_ENGLISH (bit 16)
        self.raw[0x1F] = ((self.menu_options() >> 16) & 1) as u8;

        // Copy raw Tidus name bytes verbatim from SaveData.names[0] (0x634C, up to NUL)
        // into SaveSummary.name (0x20..0x40) so JP/EN encoding is NEVER mangled.
        let body_name_off = SAVE_SUMMARY_SIZE + OFF_NAMES;
        let name_slice = &self.raw[body_name_off..body_name_off + 0x14];
        if name_slice[0] != 0 {
            let len = name_slice.iter().position(|&b| b == 0).unwrap_or(0x13);
            let copy_bytes = name_slice[..len].to_vec();
            self.raw[0x20..0x40].fill(0);
            self.raw[0x20..0x20 + copy_bytes.len()].copy_from_slice(&copy_bytes);
        }

        // Recalculate exact FFX CRC16 (TkCalcCrc16)
        let crc = self.compute_crc16();
        self.wr_u16(0x1A, crc);
        self.wr_u32(SAVE_SUMMARY_SIZE + OFF_CHECKSUM, crc as u32);
    }

    // --- Summary & top-level fields ---
    pub fn sequence(&self) -> u32 {
        self.rd_u32(0x00)
    }
    /// Tells a save with a wrong checksum from a file that is no save at all.
    pub fn plausible(&self) -> bool {
        self.raw[0x1D] == 1
            && (0..=999_999_999).contains(&self.gil())
            && (1..=99_999).contains(&self.rd_i32(SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + 0x24))
            && (self.location().area as usize) < AREAS.len()
    }
    pub fn slot(&self) -> u8 {
        self.raw[0x04]
    }
    pub fn set_slot(&mut self, slot: u8) {
        self.raw[0x04] = slot;
    }

    /// Whether a Japanese disc was set to English. The other versions of the game leave this off.
    pub fn is_english_encoding(&self) -> bool {
        (self.menu_options() >> 16) & 1 != 0
    }

    pub fn set_english_encoding(&mut self, english: bool) {
        let mut opts = self.menu_options();
        if english {
            opts |= 1 << 16;
        } else {
            opts &= !(1 << 16);
        }
        self.set_menu_options(opts);
        self.raw[0x1F] = if english { 1 } else { 0 };
    }

    pub fn tidus_name(&self) -> String {
        self.character_name(0)
    }

    /// The game reads the name from the save data; the copy in the summary is for the list of saves.
    pub fn set_tidus_name(&mut self, name: &str) {
        self.set_character_name(0, name);
        let enc = text::encode_ffx_string(name, NAME_STRIDE);
        self.raw[0x20..0x40].fill(0);
        self.raw[0x20..0x20 + enc.len()].copy_from_slice(&enc);
    }

    /// Names of the seven characters, Seymour and the ten aeons.
    pub fn character_name(&self, id: usize) -> String {
        let at = SAVE_SUMMARY_SIZE + OFF_NAMES + id * NAME_STRIDE;
        text::decode_ffx_string(&self.raw[at..at + NAME_STRIDE])
    }

    pub fn set_character_name(&mut self, id: usize, name: &str) {
        let at = SAVE_SUMMARY_SIZE + OFF_NAMES + id * NAME_STRIDE;
        let enc = text::encode_ffx_string(name, NAME_STRIDE);
        self.raw[at..at + NAME_STRIDE].fill(0);
        self.raw[at..at + enc.len()].copy_from_slice(&enc);
    }

    pub fn play_seconds(&self) -> i32 {
        self.rd_i32(SAVE_SUMMARY_SIZE + OFF_PLAY_SECONDS)
    }
    pub fn set_play_seconds(&mut self, secs: i32) {
        self.wr_i32(SAVE_SUMMARY_SIZE + OFF_PLAY_SECONDS, secs.max(0));
        self.wr_i32(0x10, secs.max(0));
    }

    pub fn gil(&self) -> i32 {
        self.rd_i32(SAVE_SUMMARY_SIZE + OFF_PARTY_GIL)
    }
    pub fn set_gil(&mut self, gil: i32) {
        let clamped = gil.clamp(0, 999_999_999);
        self.wr_i32(SAVE_SUMMARY_SIZE + OFF_PARTY_GIL, clamped);
        self.wr_i32(0x14, clamped);
    }

    pub fn battle_count(&self) -> i32 {
        self.rd_i32(SAVE_SUMMARY_SIZE + OFF_BATTLE_COUNT)
    }
    pub fn set_battle_count(&mut self, count: i32) {
        self.wr_i32(SAVE_SUMMARY_SIZE + OFF_BATTLE_COUNT, count.max(0));
    }

    pub fn al_bhed_flags(&self) -> u32 {
        self.rd_u32(SAVE_SUMMARY_SIZE + OFF_ALBHED_FLAGS)
    }
    pub fn set_al_bhed_flags(&mut self, mask: u32) {
        self.wr_u32(SAVE_SUMMARY_SIZE + OFF_ALBHED_FLAGS, mask & 0x03FF_FFFF);
        for i in 0..26 {
            self.set_key_item(FIRST_PRIMER_KEY + i, mask & (1 << i) != 0);
        }
    }

    pub fn key_item(&self, id: usize) -> bool {
        self.raw[SAVE_SUMMARY_SIZE + OFF_KEY_ITEMS + id / 8] & (1 << (id % 8)) != 0
    }
    pub fn set_key_item(&mut self, id: usize, have: bool) {
        let byte = &mut self.raw[SAVE_SUMMARY_SIZE + OFF_KEY_ITEMS + id / 8];
        if have {
            *byte |= 1 << (id % 8);
        } else {
            *byte &= !(1 << (id % 8));
        }
    }

    pub fn menu_options(&self) -> u32 {
        self.rd_u32(SAVE_SUMMARY_SIZE + OFF_MENU_OPTIONS)
    }
    pub fn set_menu_options(&mut self, flags: u32) {
        self.wr_u32(SAVE_SUMMARY_SIZE + OFF_MENU_OPTIONS, flags);
    }

    pub fn story_progress(&self) -> u16 {
        self.rd_u16(SAVE_SUMMARY_SIZE + OFF_STORY_PROGRESS)
    }
    pub fn set_story_progress(&mut self, v: u16) {
        self.wr_u16(SAVE_SUMMARY_SIZE + OFF_STORY_PROGRESS, v);
    }

    pub fn yojimbo_compatibility(&self) -> i32 {
        self.rd_i32(SAVE_SUMMARY_SIZE + OFF_YOJIMBO_COMPAT)
    }
    pub fn set_yojimbo_compatibility(&mut self, v: i32) {
        self.wr_i32(SAVE_SUMMARY_SIZE + OFF_YOJIMBO_COMPAT, v.clamp(0, 255));
    }

    pub fn location(&self) -> SaveLocation {
        let base = SAVE_SUMMARY_SIZE + OFF_LOCATION;
        SaveLocation {
            event_id: self.rd_u16(base + 0),
            previous_event_id: self.rd_u16(base + 2),
            map: self.rd_u16(base + 4),
            previous_map: self.rd_u16(base + 6),
            map_param: self.rd_u16(base + 8),
            previous_map_param: self.rd_u16(base + 10),
            entry: self.raw[base + 12],
            previous_entry: self.raw[base + 13],
            area: self.rd_u16(base + 14),
        }
    }

    pub fn set_location(&mut self, loc: &SaveLocation) {
        let base = SAVE_SUMMARY_SIZE + OFF_LOCATION;
        self.wr_u16(base + 0, loc.event_id);
        self.wr_u16(base + 2, loc.previous_event_id);
        self.wr_u16(base + 4, loc.map);
        self.wr_u16(base + 6, loc.previous_map);
        self.wr_u16(base + 8, loc.map_param);
        self.wr_u16(base + 10, loc.previous_map_param);
        self.raw[base + 12] = loc.entry;
        self.raw[base + 13] = loc.previous_entry;
        self.wr_u16(base + 14, loc.area);
        self.wr_u16(0x18, loc.area);
    }

    // --- Party Slots (18 characters/aeons) ---
    pub fn party_member(&self, id: usize) -> PartyMember {
        let base = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE;
        let mut base_stats = [0u8; 8];
        base_stats.copy_from_slice(&self.raw[base + 0x0C..base + 0x14]);
        // What the game will compute, which is not always what is written there.
        let v = self.values(id);
        PartyMember {
            id,
            name: CHARACTER_NAMES.get(id).copied().unwrap_or("Unknown").to_string(),
            base_hp: self.rd_i32(base + 0x04),
            base_mp: self.rd_i32(base + 0x08),
            base_stats,
            ap: self.rd_i32(base + 0x14),
            next_ap: self.rd_i32(base + 0x18),
            hp: self.rd_i32(base + 0x1C),
            mp: self.rd_i32(base + 0x20),
            max_hp: v.hp,
            max_mp: v.mp,
            party_flags: self.raw[base + 0x2C],
            weapon_slot: self.raw[base + 0x2D],
            armor_slot: self.raw[base + 0x2E],
            stats: v.stats.map(|s| s as u8),
            overdrive_mode: self.raw[base + 0x38],
            overdrive: self.raw[base + 0x39],
            overdrive_max: self.raw[base + 0x3A],
            sphere_levels: self.raw[base + 0x3B],
            sphere_levels_used: self.raw[base + 0x3C],
            battles: self.rd_i32(base + 0x50),
            kills: self.rd_i32(base + 0x54),
            knockouts: self.rd_i32(base + 0x58),
            learned_mode_mask: self.rd_i32(base + 0x88),
        }
    }

    /// Full HP, full MP and stats follow from the other values, see `grid.rs`.
    pub fn set_party_member(&mut self, m: &PartyMember) {
        if m.id >= PARTY_SLOT_COUNT {
            return;
        }
        let base = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + m.id * PARTY_SLOT_STRIDE;
        self.wr_i32(base + 0x04, m.base_hp);
        self.wr_i32(base + 0x08, m.base_mp);
        self.raw[base + 0x0C..base + 0x14].copy_from_slice(&m.base_stats);
        self.wr_i32(base + 0x14, m.ap);
        self.wr_i32(base + 0x18, m.next_ap);
        self.wr_i32(base + 0x1C, m.hp);
        self.wr_i32(base + 0x20, m.mp);
        self.raw[base + 0x2C] = m.party_flags;
        self.raw[base + 0x2D] = m.weapon_slot;
        self.raw[base + 0x2E] = m.armor_slot;
        self.raw[base + 0x38] = m.overdrive_mode;
        self.raw[base + 0x39] = m.overdrive;
        self.raw[base + 0x3A] = m.overdrive_max;
        self.raw[base + 0x3B] = m.sphere_levels;
        self.raw[base + 0x3C] = m.sphere_levels_used;
        self.wr_i32(base + 0x50, m.battles);
        self.wr_i32(base + 0x54, m.kills);
        self.wr_i32(base + 0x58, m.knockouts);
        self.wr_i32(base + 0x88, m.learned_mode_mask);
        self.refresh();
    }

    // --- Items ---
    pub fn item(&self, slot: usize) -> ItemEntry {
        let id = self.rd_u16(SAVE_SUMMARY_SIZE + OFF_ITEM_IDS + slot * 2);
        let count = self.raw[SAVE_SUMMARY_SIZE + OFF_ITEM_COUNTS + slot];
        ItemEntry { slot, id, count }
    }

    pub fn set_item(&mut self, slot: usize, id: u16, count: u8) {
        if slot >= ITEM_SLOT_COUNT {
            return;
        }
        self.wr_u16(SAVE_SUMMARY_SIZE + OFF_ITEM_IDS + slot * 2, id);
        self.raw[SAVE_SUMMARY_SIZE + OFF_ITEM_COUNTS + slot] = count;
    }

    /// How many of an item the party carries.
    pub fn item_count(&self, id: u16) -> u8 {
        (0..ITEM_SLOT_COUNT)
            .map(|slot| self.item(slot))
            .find(|it| it.id == id && it.count > 0)
            .map_or(0, |it| it.count)
    }

    /// Sets the number of an item the way the game does: in its slot, else in the first empty one.
    pub fn set_item_count(&mut self, id: u16, count: u8) {
        let count = count.min(ITEM_STACK_MAX);
        let slot = (0..ITEM_SLOT_COUNT)
            .find(|&s| self.item(s).id == id && self.item(s).count > 0)
            .or_else(|| (0..ITEM_SLOT_COUNT).find(|&s| self.item(s).id == 0 || self.item(s).count == 0));
        match slot {
            Some(slot) if count > 0 => self.set_item(slot, id, count),
            Some(slot) if self.item(slot).id == id => self.set_item(slot, SLOT_EMPTY, 0),
            _ => {}
        }
    }

    // --- Equipment ---
    pub fn equipment(&self, index: usize) -> EquipmentSlot {
        let base = SAVE_SUMMARY_SIZE + OFF_EQUIPMENT + index * EQUIPMENT_STRIDE;
        EquipmentSlot {
            index,
            name_id: self.rd_u16(base + 0),
            occupied: self.raw[base + 2],
            flags: self.raw[base + 3],
            owner: self.raw[base + 4],
            kind: self.raw[base + 5],
            equipped_by: self.raw[base + 6],
            damage_formula: self.raw[base + 8],
            attack_power: self.raw[base + 9],
            crit_bonus: self.raw[base + 10],
            slots: self.raw[base + 11],
            model: self.rd_u16(base + 12),
            abilities: [
                self.rd_u16(base + 14),
                self.rd_u16(base + 16),
                self.rd_u16(base + 18),
                self.rd_u16(base + 20),
            ],
        }
    }

    pub fn set_equipment(&mut self, eq: &EquipmentSlot) {
        if eq.index >= EQUIPMENT_COUNT {
            return;
        }
        let base = SAVE_SUMMARY_SIZE + OFF_EQUIPMENT + eq.index * EQUIPMENT_STRIDE;
        self.wr_u16(base + 0, eq.name_id);
        self.raw[base + 2] = eq.occupied;
        self.raw[base + 3] = eq.flags;
        self.raw[base + 4] = eq.owner;
        self.raw[base + 5] = eq.kind;
        self.raw[base + 6] = eq.equipped_by;
        self.raw[base + 8] = eq.damage_formula;
        self.raw[base + 9] = eq.attack_power;
        self.raw[base + 10] = eq.crit_bonus;
        self.raw[base + 11] = eq.slots;
        self.wr_u16(base + 12, eq.model);
        self.wr_u16(base + 14, eq.abilities[0]);
        self.wr_u16(base + 16, eq.abilities[1]);
        self.wr_u16(base + 18, eq.abilities[2]);
        self.wr_u16(base + 20, eq.abilities[3]);
    }

    // --- Quick convenience helpers ---
    pub fn heal_all(&mut self) {
        for id in 0..PARTY_SLOT_COUNT {
            let mut m = self.party_member(id);
            if m.max_hp > 0 {
                m.hp = m.max_hp;
                m.mp = m.max_mp;
                self.set_party_member(&m);
            }
        }
    }

    pub fn max_party(&mut self) {
        self.set_gil(99_999_999);
        for id in 0..7 {
            self.max_member(id);
        }
    }

    /// Full strength for one character.
    pub fn max_member(&mut self, id: usize) {
        let mut m = self.party_member(id);
        m.sphere_levels = 99;
        m.overdrive_max = m.overdrive_max.max(100);
        m.overdrive = m.overdrive_max;
        m.learned_mode_mask = 0x1FFFF;
        self.set_party_member(&m);
        for i in 0..8 {
            self.set_stat(id, i, 255);
        }
        let (hp, mp) = self.limits(id);
        self.set_full_hp(id, hp);
        self.set_full_mp(id, mp);
    }

    /// 99 of each consumable (the first 64 items), without touching what else is carried.
    pub fn fill_common_items(&mut self) {
        for i in 0..64 {
            self.set_item_count(ITEM_BASE + i, ITEM_STACK_MAX);
        }
    }

    /// 99 of every item in the game.
    pub fn fill_all_items(&mut self) {
        for i in 0..ITEMS.len() as u16 {
            self.set_item_count(ITEM_BASE + i, ITEM_STACK_MAX);
        }
    }

    pub fn unlock_all_al_bhed(&mut self) {
        self.set_al_bhed_flags(0x03FF_FFFF);
    }

    /// Moves the save to another event. After loading, the game goes on at the event in `resume` and takes the
    /// map from the snapshot, so changing the location alone has no effect.
    pub fn go_to(&mut self, event_id: u16, map: u16, entry: u8, area: u16) {
        self.set_location(&SaveLocation {
            event_id,
            previous_event_id: event_id,
            map,
            previous_map: map,
            map_param: 0,
            previous_map_param: 0,
            entry,
            previous_entry: 0,
            area,
        });
        let resume = SAVE_SUMMARY_SIZE + OFF_RESUME;
        self.wr_u16(resume, entry as u16);
        self.wr_u16(resume + 2, event_id);
        let snapshot = SAVE_SUMMARY_SIZE + OFF_SNAPSHOT;
        for (i, v) in [event_id, event_id, map, map, 0, 0, entry as u16, 0].into_iter().enumerate() {
            self.wr_u16(snapshot + i * 2, v);
        }
        self.raw[SAVE_SUMMARY_SIZE + OFF_HAS_AREA_OVERRIDE] = 0;
    }

    pub fn apply_warp_preset(&mut self, preset: &ChapterPreset) {
        self.go_to(preset.event_id, preset.map_id, preset.entry, preset.area_id);
        if let Some(sp) = preset.story_progress {
            self.set_story_progress(sp);
        }
    }

    pub fn to_snapshot_json(&self) -> SaveSnapshotJson {
        let party = (0..PARTY_SLOT_COUNT).map(|i| self.party_member(i)).collect();
        let items = (0..ITEM_SLOT_COUNT)
            .map(|i| self.item(i))
            .filter(|it| it.id != 0x00FF && it.id != 0 && it.count > 0)
            .collect();
        let equipment = (0..EQUIPMENT_COUNT)
            .map(|i| self.equipment(i))
            .filter(|e| e.occupied != 0)
            .collect();
        SaveSnapshotJson {
            slot: self.slot(),
            gil: self.gil(),
            play_seconds: self.play_seconds(),
            battle_count: self.battle_count(),
            al_bhed_flags: self.al_bhed_flags(),
            story_progress: self.story_progress(),
            location: self.location(),
            tidus_name: self.tidus_name(),
            party,
            items,
            equipment,
        }
    }

    pub fn apply_snapshot_json(&mut self, snap: &SaveSnapshotJson) {
        self.set_slot(snap.slot);
        self.set_gil(snap.gil);
        self.set_play_seconds(snap.play_seconds);
        self.set_battle_count(snap.battle_count);
        self.set_al_bhed_flags(snap.al_bhed_flags);
        self.set_story_progress(snap.story_progress);
        self.set_location(&snap.location);
        self.set_tidus_name(&snap.tidus_name);
        for m in &snap.party {
            self.set_party_member(m);
        }
        for it in &snap.items {
            self.set_item(it.slot, it.id, it.count);
        }
        for eq in &snap.equipment {
            self.set_equipment(eq);
        }
        self.refresh();
        self.sync_summary_and_checksum();
    }
}

#[derive(Debug, Clone, Copy)]
pub struct ChapterPreset {
    pub id: &'static str,
    pub label: &'static str,
    pub event_id: u16,
    pub map_id: u16,
    pub entry: u8,
    pub area_id: u16,
    pub story_progress: Option<u16>,
}

/// Places to start from. Each was loaded in the game: the event, its map and the place name belong together.
pub const CHAPTER_PRESETS: &[ChapterPreset] = &[
    ChapterPreset { id: "zanarkand-intro", label: "Dream Zanarkand (Overpass)", event_id: 389, map_id: 18, entry: 0, area_id: 332, story_progress: Some(16) },
    ChapterPreset { id: "baaj-ruins", label: "Baaj Temple (Submerged Ruins)", event_id: 48, map_id: 30, entry: 0, area_id: 9, story_progress: Some(42) },
    ChapterPreset { id: "besaid-beach", label: "Besaid Island (Beach)", event_id: 19, map_id: 66, entry: 1, area_id: 28, story_progress: Some(110) },
    ChapterPreset { id: "besaid-village", label: "Besaid Village", event_id: 17, map_id: 75, entry: 0, area_id: 35, story_progress: Some(120) },
    ChapterPreset { id: "besaid-cloister", label: "Besaid Cloister of Trials", event_id: 122, map_id: 86, entry: 0, area_id: 44, story_progress: Some(165) },
    ChapterPreset { id: "ss-liki", label: "S.S. Liki (Deck)", event_id: 61, map_id: 97, entry: 0, area_id: 51, story_progress: Some(230) },
    ChapterPreset { id: "kilika-port", label: "Kilika Port", event_id: 43, map_id: 116, entry: 0, area_id: 60, story_progress: Some(290) },
    ChapterPreset { id: "kilika-woods", label: "Kilika Woods", event_id: 18, map_id: 131, entry: 0, area_id: 70, story_progress: Some(330) },
    ChapterPreset { id: "luca-stadium", label: "Luca (Harbour Bridge)", event_id: 77, map_id: 183, entry: 0, area_id: 110, story_progress: Some(460) },
    ChapterPreset { id: "miihen-highroad", label: "Mi'ihen Highroad", event_id: 95, map_id: 210, entry: 0, area_id: 117, story_progress: Some(710) },
    ChapterPreset { id: "mushroom-rock", label: "Mushroom Rock Road", event_id: 79, map_id: 220, entry: 0, area_id: 128, story_progress: Some(810) },
    ChapterPreset { id: "djose-highroad", label: "Djose Highroad", event_id: 93, map_id: 224, entry: 0, area_id: 132, story_progress: Some(980) },
    ChapterPreset { id: "moonflow", label: "Moonflow (South Bank)", event_id: 75, map_id: 245, entry: 0, area_id: 148, story_progress: Some(1080) },
    ChapterPreset { id: "guadosalam", label: "Guadosalam", event_id: 135, map_id: 265, entry: 0, area_id: 164, story_progress: Some(1210) },
    ChapterPreset { id: "farplane", label: "The Farplane", event_id: 193, map_id: 281, entry: 0, area_id: 178, story_progress: Some(1280) },
    ChapterPreset { id: "thunder-plains", label: "Thunder Plains (South)", event_id: 140, map_id: 300, entry: 0, area_id: 179, story_progress: Some(1400) },
    ChapterPreset { id: "macalania-woods", label: "Macalania Woods", event_id: 110, map_id: 310, entry: 0, area_id: 188, story_progress: Some(1500) },
    ChapterPreset { id: "macalania-lake", label: "Lake Macalania (Agency)", event_id: 164, map_id: 330, entry: 0, area_id: 202, story_progress: Some(1580) },
    ChapterPreset { id: "bikanel-desert", label: "Sanubia Desert (Bikanel)", event_id: 129, map_id: 350, entry: 0, area_id: 214, story_progress: Some(1760) },
    ChapterPreset { id: "airship-bridge", label: "Fahrenheit Airship (Bridge)", event_id: 194, map_id: 388, entry: 0, area_id: 235, story_progress: Some(2000) },
    ChapterPreset { id: "bevelle-bridge", label: "Bevelle (Main Gate)", event_id: 208, map_id: 406, entry: 0, area_id: 246, story_progress: Some(2200) },
    ChapterPreset { id: "calm-lands", label: "Calm Lands", event_id: 223, map_id: 425, entry: 0, area_id: 265, story_progress: Some(2440) },
    ChapterPreset { id: "mt-gagazet", label: "Mt. Gagazet (Mountain Trail)", event_id: 244, map_id: 486, entry: 0, area_id: 279, story_progress: Some(2600) },
    ChapterPreset { id: "zanarkand-ruins", label: "Zanarkand Ruins", event_id: 313, map_id: 501, entry: 0, area_id: 7, story_progress: Some(2850) },
    ChapterPreset { id: "inside-sin", label: "Inside Sin (Sea of Sorrow)", event_id: 203, map_id: 582, entry: 0, area_id: 309, story_progress: Some(3100) },
];

pub fn find_preset(id: &str) -> Option<&'static ChapterPreset> {
    CHAPTER_PRESETS
        .iter()
        .find(|p| p.id.eq_ignore_ascii_case(id))
}

pub fn item_name(id: u16) -> &'static str {
    id.checked_sub(ITEM_BASE)
        .and_then(|i| ITEMS.get(i as usize))
        .copied()
        .unwrap_or("Item")
}

/// Name of an equipment ability; None for an empty place.
pub fn ability_name(id: u16) -> Option<&'static str> {
    id.checked_sub(ABILITY_BASE)
        .and_then(|i| ABILITIES.get(i as usize))
        .copied()
}

pub fn area_name(area: u16) -> &'static str {
    match AREAS.get(area as usize) {
        Some(&name) if area != 0 => name,
        _ => "Unknown place",
    }
}

pub fn format_play_time(secs: i32) -> String {
    let s = secs.max(0) as u64;
    let h = s / 3600;
    let m = (s % 3600) / 60;
    let sec = s % 60;
    format!("{:02}:{:02}:{:02}", h, m, sec)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crc16_matches_known_ffx_zero_body() {
        let mut save = FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap();
        save.set_gil(12345);
        save.sync_summary_and_checksum();
        assert!(save.checksum_valid());
        assert_eq!(save.gil(), 12345);
    }

    fn blank() -> FfxSave {
        FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap()
    }

    #[test]
    fn warp_moves_the_place_the_game_resumes_at() {
        let mut save = blank();
        save.apply_warp_preset(find_preset("kilika-port").unwrap());
        assert_eq!(save.location().event_id, 43);
        assert_eq!(save.rd_u16(SAVE_SUMMARY_SIZE + OFF_RESUME + 2), 43);
        assert_eq!(save.rd_u16(SAVE_SUMMARY_SIZE + OFF_SNAPSHOT), 43);
        assert_eq!(save.rd_u16(SAVE_SUMMARY_SIZE + OFF_SNAPSHOT + 4), 116);
    }

    #[test]
    fn presets_agree_with_the_event_table() {
        for p in CHAPTER_PRESETS {
            assert!(EVENTS.iter().any(|e| e.0 == p.event_id && e.1 == p.map_id), "{}", p.id);
        }
    }

    #[test]
    fn name_goes_to_the_save_data() {
        let mut save = blank();
        save.set_tidus_name("Someone");
        assert_eq!(save.character_name(0), "Someone");
        assert_eq!(text::decode_ffx_string(&save.raw[0x20..0x40]), "Someone");
        save.set_tidus_name("A name much too long for the game");
        assert_eq!(save.character_name(0).len(), NAME_STRIDE - 1);
        assert_eq!(save.character_name(1), "");
    }

    #[test]
    fn item_counts_use_one_slot() {
        let mut save = blank();
        save.set_item_count(0x2001, 5);
        save.set_item_count(0x2000, 200);
        assert_eq!((save.item(0).id, save.item(0).count), (0x2001, 5));
        assert_eq!(save.item_count(0x2000), 99);
        save.set_item_count(0x2001, 0);
        assert_eq!((save.item(0).id, save.item(0).count), (SLOT_EMPTY, 0));
        save.set_item_count(0x2002, 0);
        assert_eq!(save.item(0).id, SLOT_EMPTY);
        save.fill_all_items();
        assert!((0..112).all(|i| save.item_count(0x2000 + i) == 99));
        assert_eq!((0..ITEM_SLOT_COUNT).filter(|&s| save.item(s).count > 0).count(), 112);
    }

    #[test]
    fn primers_are_key_items_too() {
        let mut save = blank();
        save.set_al_bhed_flags(1 | 1 << 25);
        assert!(save.key_item(4) && save.key_item(29) && !save.key_item(5));
    }

    #[test]
    fn hd_roundtrip_preserves_trailer() {
        let mut raw = vec![0u8; 0x6928];
        raw[0x6500] = 0xAB;
        raw[0x6927] = 0xCD;
        let mut save = FfxSave::from_bytes(&raw).unwrap();
        save.set_gil(99999);
        let out = save.to_hd_bytes();
        assert_eq!(out.len(), 0x6928);
        assert_eq!(out[0x6500], 0xAB);
        assert_eq!(out[0x6927], 0xCD);
        let reloaded = FfxSave::from_bytes(&out).unwrap();
        assert!(reloaded.checksum_valid());
        assert_eq!(reloaded.gil(), 99999);
    }

    #[test]
    fn jp_encoded_name_bytes_preserved_verbatim_on_sync() {
        let mut raw = vec![0u8; SAVE_FILE_SIZE];
        // Simulated JP-encoded Tidus name in SaveData.names[0] with SAVE_OPTION_ENGLISH == 0
        let jp_bytes = [0x92u8, 0xA1, 0x8F, 0x90, 0x00];
        let body_off = SAVE_SUMMARY_SIZE + OFF_NAMES;
        raw[body_off..body_off + jp_bytes.len()].copy_from_slice(&jp_bytes);
        let mut save = FfxSave::from_bytes(&raw).unwrap();
        save.set_gil(50000);
        save.sync_summary_and_checksum();
        assert_eq!(&save.raw[0x20..0x20 + jp_bytes.len()], &jp_bytes);
        assert_eq!(save.raw[0x1F], 0); // language == 0 (JP)
        assert!(save.checksum_valid());
    }
}
