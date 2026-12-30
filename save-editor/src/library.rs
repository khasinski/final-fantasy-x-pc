//! What the window works on: the memory cards and files found on this computer, the saves on them with their
//! history, and a copy of every file before it is written.

use crate::card_dir::{list_card_dir_saves, read_card_dir_save, write_card_dir_save};
use crate::ffx_hd::{read_hd_or_raw_save, write_hd_save, write_raw_save};
use crate::mc_ps2::Ps2MemCard;
use crate::psu;
use crate::words::{self, say, tr};
use crate::save::grid::GRID_PEOPLE;
use crate::save::{
    area_name, format_play_time, item_name, FfxSave, SaveRegion, CHARACTER_NAMES, EQUIPMENT_COUNT, ITEMS, ITEM_BASE,
    KEY_ITEMS, PARTY_SLOT_COUNT,
};
use anyhow::{anyhow, bail, Context, Result};
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const UNDO_STEPS: usize = 200;
const BACKUPS_KEPT: usize = 40;
/// Changes closer together than this are one step to undo, such as a number being dragged.
const ONE_CHANGE: Duration = Duration::from_millis(600);
pub const LAST_SLOT: u8 = 98;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CardKind {
    /// Card image of PCSX2 or another emulator
    Ps2,
    /// A folder with one folder per save: the card of ffx-pc, or a folder card of PCSX2
    Folder,
    /// A single save: FFX HD, raw or .psu
    Single,
}

pub struct Slot {
    pub dir_name: String,
    pub region: SaveRegion,
    pub index: u8,
    pub save: FfxSave,
    /// The checksum was wrong when the save was read. The game refuses such a save; writing it repairs it.
    pub broken: bool,
    original: Vec<u8>,
    undo: Vec<Vec<u8>>,
    redo: Vec<Vec<u8>>,
    last_change: Option<Instant>,
}

impl Slot {
    /// From a Japanese disc, which can be set to English
    pub fn from_japan(&self) -> bool {
        matches!(self.region, SaveRegion::Jp | SaveRegion::JpIntl)
    }

    /// The names are in Japanese letters, which this editor cannot write.
    pub fn japanese(&self) -> bool {
        self.from_japan() && !self.save.is_english_encoding()
    }

    fn new(dir_name: String, region: SaveRegion, index: u8, save: FfxSave) -> Self {
        Self {
            broken: !save.checksum_valid(),
            original: save.raw.clone(),
            dir_name,
            region,
            index,
            save,
            undo: Vec::new(),
            redo: Vec::new(),
            last_change: None,
        }
    }

    pub fn changed(&self) -> bool {
        self.save.raw != self.original
    }

    /// Call after a frame with the bytes from before it.
    pub fn remember(&mut self, before: Vec<u8>) {
        if before == self.save.raw {
            return;
        }
        if self.last_change.is_none_or(|t| t.elapsed() > ONE_CHANGE) {
            self.undo.push(before);
            if self.undo.len() > UNDO_STEPS {
                self.undo.remove(0);
            }
        }
        self.redo.clear();
        self.last_change = Some(Instant::now());
    }

    pub fn can_undo(&self) -> bool {
        !self.undo.is_empty()
    }

    pub fn undo(&mut self) {
        if let Some(raw) = self.undo.pop() {
            self.redo.push(std::mem::replace(&mut self.save.raw, raw));
            self.last_change = None;
        }
    }

    pub fn redo(&mut self) {
        if let Some(raw) = self.redo.pop() {
            self.undo.push(std::mem::replace(&mut self.save.raw, raw));
            self.last_change = None;
        }
    }

    pub fn revert(&mut self) {
        let before = std::mem::replace(&mut self.save.raw, self.original.clone());
        self.last_change = None;
        self.remember(before);
        self.last_change = None;
    }

    /// One line that tells saves apart.
    pub fn summary(&self) -> String {
        let s = &self.save;
        let place = tr(area_name(s.location().area));
        say("{}  -  {}  -  {} gil", &[&place, &format_play_time(s.play_seconds()), &thousands(s.gil() as i64)])
    }

    /// What differs from the file, in words.
    pub fn changes(&self) -> Vec<String> {
        let was = FfxSave { raw: self.original.clone(), hd_trailer: Vec::new() };
        let now = &self.save;
        let mut out = Vec::new();
        let mut line = |what: &str, a: String, b: String| {
            if a != b {
                out.push(format!("{}: {a} -> {b}", tr(what)));
            }
        };
        line("Name", was.tidus_name(), now.tidus_name());
        line("Gil", thousands(was.gil() as i64), thousands(now.gil() as i64));
        line("Play time", format_play_time(was.play_seconds()), format_play_time(now.play_seconds()));
        let place = |s: &FfxSave| {
            let l = s.location();
            say("{} (event {})", &[&tr(area_name(l.area)), &l.event_id])
        };
        line("Place", place(&was), place(now));
        line("Story", was.story_progress().to_string(), now.story_progress().to_string());
        line("Battles", was.battle_count().to_string(), now.battle_count().to_string());
        for (id, name) in CHARACTER_NAMES.iter().enumerate().take(PARTY_SLOT_COUNT) {
            let (a, b) = (was.party_member(id), now.party_member(id));
            line(&format!("{name}, HP"), a.max_hp.to_string(), b.max_hp.to_string());
            line(&format!("{name}, MP"), a.max_mp.to_string(), b.max_mp.to_string());
            line(&format!("{name}, {}", tr("sphere levels")), a.sphere_levels.to_string(), b.sphere_levels.to_string());
            let stats = |s: [u8; 8]| s.map(|v| v.to_string()).join(" ");
            line(&format!("{name}, {}", tr("stats")), stats(a.stats), stats(b.stats));
        }
        for id in 0..PARTY_SLOT_COUNT {
            let inside = |s: &FfxSave| tr(if s.party_member(id).in_party() { "Yes" } else { "No" }).to_string();
            line(&format!("{}, {}", CHARACTER_NAMES[id], tr("in the party")), inside(&was), inside(now));
            if id < GRID_PEOPLE {
                let nodes = |s: &FfxSave| s.activated(id).to_string();
                line(&format!("{}, {}", CHARACTER_NAMES[id], tr("activated nodes")), nodes(&was), nodes(now));
            }
        }
        for i in 0..ITEMS.len() as u16 {
            let id = ITEM_BASE + i;
            line(item_name(id), was.item_count(id).to_string(), now.item_count(id).to_string());
        }
        for (i, name) in KEY_ITEMS.iter().enumerate().filter(|(_, n)| !n.is_empty()) {
            let have = |s: &FfxSave| tr(if s.key_item(i) { "Yes" } else { "No" }).to_string();
            line(name, have(&was), have(now));
        }
        let gear = (0..EQUIPMENT_COUNT)
            .filter(|&i| format!("{:?}", was.equipment(i)) != format!("{:?}", now.equipment(i)))
            .count();
        if gear > 0 {
            out.push(say("Equipment: {} changed", &[&gear]));
        }
        if out.is_empty() && self.changed() {
            out.push(tr("Advanced values").into());
        }
        out
    }
}

pub struct Card {
    pub path: PathBuf,
    pub kind: CardKind,
    pub title: String,
    pub slots: Vec<Slot>,
    pub problem: Option<String>,
}

/// The file on disk is no longer the one that was read, most likely because the game saved.
#[derive(Debug)]
pub struct ChangedOnDisk;

impl std::fmt::Display for ChangedOnDisk {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "the save was changed by another program")
    }
}
impl std::error::Error for ChangedOnDisk {}

fn kind_of(path: &Path) -> CardKind {
    let ext = path.extension().and_then(|e| e.to_str()).unwrap_or("").to_ascii_lowercase();
    if path.is_dir() {
        CardKind::Folder
    } else if ["ps2", "mcd", "mc2", "bin"].contains(&ext.as_str()) {
        CardKind::Ps2
    } else {
        CardKind::Single
    }
}

impl Card {
    /// Reads a card. A card that cannot be read stays in the list with its problem.
    pub fn open(path: &Path) -> Self {
        // A single save folder was chosen: its parent is the card.
        let dir_name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        let path = if path.is_dir() && path.join(&dir_name).is_file() {
            path.parent().unwrap_or(path)
        } else {
            path
        };
        let mut card = Self {
            path: path.to_path_buf(),
            kind: kind_of(path),
            title: title_of(path),
            slots: Vec::new(),
            problem: None,
        };
        match card.read() {
            Ok(slots) => card.slots = slots,
            Err(e) if card.kind == CardKind::Ps2 && format!("{e:#}").contains("superblock") => {
                card.problem = Some("not formatted yet".into());
            }
            Err(e) => card.problem = Some(format!("{e:#}")),
        }
        card
    }

    fn read(&self) -> Result<Vec<Slot>> {
        let mut slots = Vec::new();
        match self.kind {
            CardKind::Ps2 => {
                let card = Ps2MemCard::open(&self.path)?;
                for info in card.list_ffx_saves()? {
                    let save = card.read_ffx_save(&info.dir_name)?;
                    slots.push(Slot::new(info.dir_name, info.region, info.slot_index, save));
                }
            }
            CardKind::Folder => {
                for info in list_card_dir_saves(&self.path)? {
                    let save = read_card_dir_save(&self.path, &info.dir_name)?;
                    slots.push(Slot::new(info.dir_name, info.region, info.slot_index, save));
                }
            }
            CardKind::Single => {
                let save = read_hd_or_raw_save(&self.path)?;
                if !save.checksum_valid() && !save.plausible() {
                    bail!("not a Final Fantasy X save");
                }
                let name = if psu::is_psu(&self.path) {
                    psu::find_save(&fs::read(&self.path)?)?.0
                } else {
                    self.path.file_name().unwrap_or_default().to_string_lossy().into_owned()
                };
                let index = save.slot();
                slots.push(Slot::new(name.clone(), SaveRegion::from_dir_name(&name), index, save));
            }
        }
        slots.sort_by_key(|s| s.index);
        Ok(slots)
    }

    pub fn changed(&self) -> bool {
        self.slots.iter().any(Slot::changed)
    }

    /// Reads the card again unless there is something to lose.
    pub fn refresh(&mut self) {
        if !self.changed() {
            *self = Self::open(&self.path);
        }
    }

    fn file_of(&self, slot: &Slot) -> PathBuf {
        match self.kind {
            CardKind::Folder => self.path.join(&slot.dir_name).join(&slot.dir_name),
            _ => self.path.clone(),
        }
    }

    /// Writes a save back to where it came from, after a backup. Without `force` it refuses if the file has
    /// changed since it was read.
    pub fn store(&mut self, i: usize, force: bool) -> Result<()> {
        if !force {
            let disk = self.read()?;
            let same = disk
                .iter()
                .any(|s| s.dir_name == self.slots[i].dir_name && s.original == self.slots[i].original);
            if !same {
                return Err(anyhow!(ChangedOnDisk));
            }
        }
        let file = self.file_of(&self.slots[i]);
        backup(&file)?;
        let slot = &mut self.slots[i];
        slot.save.sync_summary_and_checksum();
        match self.kind {
            CardKind::Ps2 => {
                let mut card = Ps2MemCard::open(&self.path)?;
                card.write_ffx_save(slot.region, slot.index, &mut slot.save)?;
                card.save(&self.path)?;
            }
            CardKind::Folder => {
                write_card_dir_save(&self.path, slot.region, slot.index, &mut slot.save)?;
            }
            CardKind::Single if slot.save.hd_trailer.is_empty() => write_raw_save(&self.path, &mut slot.save)?,
            CardKind::Single => write_hd_save(&self.path, &mut slot.save)?,
        }
        slot.original = slot.save.raw.clone();
        slot.broken = false;
        Ok(())
    }

    pub fn free_slot(&self, region: SaveRegion) -> Option<u8> {
        (0..=LAST_SLOT).find(|&i| !self.slots.iter().any(|s| s.region == region && s.index == i))
    }

    /// Adds a copy of a save in a free slot and returns the slot.
    pub fn add_copy(&mut self, save: &FfxSave, region: SaveRegion) -> Result<u8> {
        *self = Self::open(&self.path);
        if let Some(problem) = &self.problem {
            bail!("{problem}");
        }
        let index = self.free_slot(region).context("this card has no free slot")?;
        let mut copy = FfxSave { raw: save.raw.clone(), hd_trailer: Vec::new() };
        match self.kind {
            CardKind::Ps2 => {
                backup(&self.path)?;
                let mut card = Ps2MemCard::open(&self.path)?;
                card.write_ffx_save(region, index, &mut copy)?;
                card.save(&self.path)?;
            }
            CardKind::Folder => {
                write_card_dir_save(&self.path, region, index, &mut copy)?;
            }
            CardKind::Single => bail!("this file holds a single save"),
        }
        *self = Self::open(&self.path);
        Ok(index)
    }
}

/* ---- places ---- */

fn home() -> Option<PathBuf> {
    std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(PathBuf::from)
}

/// Where programs keep their data: SDL's folder for ffx-pc, and ours.
fn data_dir() -> Option<PathBuf> {
    if cfg!(windows) {
        std::env::var_os("APPDATA").map(PathBuf::from)
    } else if cfg!(target_os = "macos") {
        home().map(|h| h.join("Library/Application Support"))
    } else {
        std::env::var_os("XDG_DATA_HOME").map(PathBuf::from).or_else(|| home().map(|h| h.join(".local/share")))
    }
}

/// The memory card of ffx-pc: the one from its settings, else the folder it uses by default.
pub fn game_card() -> Option<PathBuf> {
    let folder = data_dir()?.join("ffx-pc");
    let settings = fs::read_to_string(folder.join("settings.ini")).unwrap_or_default();
    let chosen = settings.lines().find_map(|line| {
        let (key, value) = line.split_once('=')?;
        (key.trim() == "card" && !value.trim().is_empty()).then(|| PathBuf::from(value.trim()))
    });
    Some(chosen.unwrap_or_else(|| folder.join("card")))
}

fn own_dir() -> Option<PathBuf> {
    std::env::var_os("FFX_SAVE_EDITOR_DATA").map(PathBuf::from).or_else(|| Some(data_dir()?.join("ffx-save-editor")))
}

fn title_of(path: &Path) -> String {
    if game_card().as_deref() == Some(path) {
        return "This game (ffx-pc)".into();
    }
    let name = path.file_name().unwrap_or_default().to_string_lossy().into_owned();
    let text = path.to_string_lossy();
    if text.contains("PCSX2") {
        format!("PCSX2, {name}")
    } else if name.starts_with("ffx_") {
        format!("FFX HD Remaster, {name}")
    } else {
        name
    }
}

/// Every place on this computer that is known to hold saves.
pub fn discover() -> Vec<PathBuf> {
    let mut found: Vec<PathBuf> = game_card().into_iter().filter(|p| p.is_dir()).collect();
    let mut folders = Vec::new();
    if let Some(h) = home() {
        folders.push(h.join("Library/Application Support/PCSX2/memcards"));
        folders.push(h.join(".config/PCSX2/memcards"));
        folders.push(h.join(".var/app/net.pcsx2.PCSX2/config/PCSX2/memcards"));
        folders.push(h.join("Documents/PCSX2/memcards"));
        let hd = h.join("Documents/SQUARE ENIX/FINAL FANTASY X&X-2 HD Remaster/FINAL FANTASY X");
        found.extend(files(&hd, |name| name.starts_with("ffx_")));
    }
    for folder in folders {
        found.extend(files(&folder, |name| name.to_ascii_lowercase().ends_with(".ps2")));
    }
    found.extend(recent());
    let mut seen = Vec::new();
    found.retain(|p| {
        let new = !seen.contains(p);
        seen.push(p.clone());
        new
    });
    found
}

fn files(folder: &Path, wanted: impl Fn(&str) -> bool) -> Vec<PathBuf> {
    let Ok(entries) = fs::read_dir(folder) else {
        return Vec::new();
    };
    let mut out: Vec<_> = entries
        .flatten()
        .filter(|e| wanted(&e.file_name().to_string_lossy()))
        .map(|e| e.path())
        .collect();
    out.sort();
    out
}

fn recent() -> Vec<PathBuf> {
    let list = own_dir().and_then(|d| fs::read_to_string(d.join("recent.txt")).ok()).unwrap_or_default();
    list.lines().map(PathBuf::from).filter(|p| p.exists()).collect()
}

/// Keeps a file that was opened by hand in the list for the next start.
pub fn add_recent(path: &Path) {
    let mut list = recent();
    list.retain(|p| p != path);
    list.insert(0, path.to_path_buf());
    list.truncate(12);
    write_recent(&list);
}

/// The language chosen last, or that of the system
pub fn load_language() {
    let kept = own_dir().and_then(|d| fs::read_to_string(d.join("language.txt")).ok());
    let code = kept.or_else(sys_locale::get_locale).unwrap_or_default();
    words::set_language(words::from_code(&code).unwrap_or(0));
}

pub fn keep_language() {
    if let Some(dir) = own_dir() {
        let _ = fs::create_dir_all(&dir).and_then(|_| fs::write(dir.join("language.txt"), words::code()));
    }
}

pub fn forget_recent(path: &Path) {
    let mut list = recent();
    list.retain(|p| p != path);
    write_recent(&list);
}

fn write_recent(list: &[PathBuf]) {
    if let Some(dir) = own_dir() {
        let text: Vec<_> = list.iter().map(|p| p.to_string_lossy()).collect();
        let _ = fs::create_dir_all(&dir).and_then(|_| fs::write(dir.join("recent.txt"), text.join("\n")));
    }
}

/* ---- backups ---- */

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Backup {
    pub path: PathBuf,
    /// Milliseconds since 1970
    pub time: u64,
}

fn backups_dir() -> Result<PathBuf> {
    Ok(own_dir().context("no folder for backups")?.join("backups"))
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_millis() as u64)
}

/// Copies a file before it is written. Nothing is written if this fails.
pub fn backup(path: &Path) -> Result<()> {
    if !path.is_file() {
        return Ok(());
    }
    let root = backups_dir()?;
    let mut time = now();
    while root.join(time.to_string()).exists() {
        time += 1;
    }
    let dir = root.join(time.to_string());
    let copy = || -> Result<()> {
        fs::create_dir_all(&dir)?;
        fs::copy(path, dir.join("data"))?;
        fs::write(dir.join("info.json"), serde_json::to_string(&Backup { path: path.to_path_buf(), time })?)?;
        Ok(())
    };
    copy().context("could not make a backup, so nothing was written")?;
    for old in backups().iter().skip(BACKUPS_KEPT) {
        let _ = fs::remove_dir_all(root.join(old.time.to_string()));
    }
    Ok(())
}

/// Newest first
pub fn backups() -> Vec<Backup> {
    let Ok(entries) = backups_dir().and_then(|d| Ok(fs::read_dir(d)?)) else {
        return Vec::new();
    };
    let mut out: Vec<Backup> = entries
        .flatten()
        .filter_map(|e| serde_json::from_str(&fs::read_to_string(e.path().join("info.json")).ok()?).ok())
        .collect();
    out.sort_by_key(|b| std::cmp::Reverse(b.time));
    out
}

/// Puts a backup back, after a backup of what is there now.
pub fn restore(b: &Backup) -> Result<()> {
    let data = fs::read(backups_dir()?.join(b.time.to_string()).join("data"))?;
    backup(&b.path)?;
    if let Some(parent) = b.path.parent() {
        fs::create_dir_all(parent)?;
    }
    fs::write(&b.path, data).with_context(|| format!("Failed to write {}", b.path.display()))
}

pub fn ago(time: u64) -> String {
    let minutes = now().saturating_sub(time) / 60_000;
    match minutes {
        0 => tr("just now").into(),
        1..=59 => say("{} min ago", &[&minutes]),
        60..=1439 => say("{} h ago", &[&(minutes / 60)]),
        _ => say("{} days ago", &[&(minutes / 1440)]),
    }
}

pub fn thousands(n: i64) -> String {
    let digits = n.unsigned_abs().to_string();
    let mut out = String::new();
    for (i, c) in digits.chars().enumerate() {
        if i > 0 && (digits.len() - i) % 3 == 0 {
            out.push(',');
        }
        out.push(c);
    }
    if n < 0 {
        out.insert(0, '-');
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::save::SAVE_FILE_SIZE;

    fn save(gil: i32) -> FfxSave {
        let mut s = FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap();
        s.set_gil(gil);
        s.sync_summary_and_checksum();
        s
    }

    /// One test, because the folder for backups comes from the environment of the whole process.
    #[test]
    fn a_save_goes_there_and_back() {
        let root = std::env::temp_dir().join(format!("ffx-save-editor-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        std::env::set_var("FFX_SAVE_EDITOR_DATA", root.join("own"));
        let folder = root.join("card");
        fs::create_dir_all(&folder).unwrap();

        let mut card = Card::open(&folder);
        assert!(card.slots.is_empty() && card.problem.is_none());
        assert_eq!(card.add_copy(&save(100), SaveRegion::Pal).unwrap(), 0);
        assert_eq!(card.add_copy(&save(200), SaveRegion::Pal).unwrap(), 1);
        assert_eq!(card.add_copy(&save(300), SaveRegion::Usa).unwrap(), 0);
        assert_eq!(card.slots.len(), 3);

        // Undo returns to the saved state, and a write makes a backup that can be restored.
        let i = card.slots.iter().position(|s| s.save.gil() == 200).unwrap();
        let before = card.slots[i].save.raw.clone();
        card.slots[i].save.set_gil(5000);
        card.slots[i].remember(before);
        assert_eq!(card.slots[i].changes(), ["Gil: 200 -> 5,000"]);
        card.slots[i].undo();
        assert!(!card.slots[i].changed());
        card.slots[i].redo();
        assert_eq!(card.slots[i].save.gil(), 5000);
        card.store(i, false).unwrap();
        assert!(!card.changed());
        let gil = |c: &Card, i: usize| Card::open(&c.path).slots[i].save.gil();
        assert_eq!(gil(&card, i), 5000);
        assert_eq!(backups().len(), 1);
        restore(&backups()[0]).unwrap();
        assert_eq!(gil(&card, i), 200);
        assert_eq!(backups().len(), 2);

        // The game saved in the meantime.
        card.slots[i].save.set_gil(7);
        let e = card.store(i, false).unwrap_err();
        assert!(e.downcast_ref::<ChangedOnDisk>().is_some());
        assert_eq!(gil(&card, i), 200);
        card.store(i, true).unwrap();
        assert_eq!(gil(&card, i), 7);

        // A single save folder opens its card, a .psu its save.
        let inner = card.path.join(&card.slots[0].dir_name);
        assert_eq!(Card::open(&inner).path, folder);
        let file = root.join("x.psu");
        fs::write(&file, psu::sample("BASLUS-20312FF090603", &save(42).raw)).unwrap();
        let mut single = Card::open(&file);
        assert_eq!((single.slots[0].region, single.slots[0].save.gil()), (SaveRegion::Usa, 42));
        single.slots[0].save.set_gil(43);
        single.store(0, false).unwrap();
        assert_eq!(gil(&single, 0), 43);
        fs::write(root.join("junk"), vec![1u8; 30000]).unwrap();
        assert!(Card::open(&root.join("junk")).problem.is_some());
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn numbers_and_times() {
        assert_eq!(thousands(1234567), "1,234,567");
        assert_eq!(thousands(-100), "-100");
        assert_eq!(ago(now()), "just now");
        assert_eq!(ago(now() - 3 * 3_600_000), "3 h ago");
    }
}
