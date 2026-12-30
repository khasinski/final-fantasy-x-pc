//! The window. Seven pages hold what most people come for; everything else is one step further, in windows opened by
//! the rows named "More...". Nothing reaches the disk before Save, and every file is copied before it is written.

use crate::ffx_hd::write_hd_save;
use crate::grid_view::{GridView, Wish};
use crate::library::{self, Backup, Card, CardKind, ChangedOnDisk, Slot};
use crate::look::{self, Keys, Nav, Number, Rows, U};
use crate::pad::Pad;
use crate::save::gear::UNEQUIPPED;
use crate::save::grid::{is_lock, kind_name, GRID_PEOPLE};
use crate::save::tables::NODE_KINDS;
use crate::save::{
    ability_name, area_name, format_play_time, item_name, FfxSave, SaveRegion, SaveSnapshotJson, ABILITIES,
    ABILITY_BASE, CHAPTER_PRESETS, CHARACTER_NAMES, EQUIPMENT_COUNT, EVENTS, ITEMS, ITEM_BASE, ITEM_SLOT_COUNT,
    KEY_ITEMS, OVERDRIVE_MODES, SLOT_EMPTY,
};
use crate::words::{self, say, tr, LANGUAGES};
use anyhow::Result;
use eframe::egui::{self, pos2, vec2, Align2, Rect, Ui};
use std::path::{Path, PathBuf};

const PAGES: [&str; 7] = ["Saves", "Story", "Party", "Items", "Equipment", "Collection", "Copy to..."];
const PAGE_HELP: [&str; 7] = [
    "Choose a save to change.",
    "Who, when and where.",
    "How strong everyone is.",
    "What the party carries.",
    "Weapons and armour.",
    "Al Bhed primers and key items.",
    "Take this save to another game or emulator.",
];
/// Strength, Defence... in the order of the save
const STATS: [(&str, &str); 8] = [
    ("Strength", "How hard physical attacks hit."),
    ("Defence", "Protects against physical attacks."),
    ("Magic", "How strong spells are."),
    ("Magic Defence", "Protects against spells."),
    ("Agility", "How often the turn comes."),
    ("Luck", "Helps to hit, to evade and to land critical hits."),
    ("Evasion", "Helps to avoid physical attacks."),
    ("Accuracy", "Helps physical attacks to hit."),
];
const REGIONS: [(SaveRegion, &str); 5] = [
    (SaveRegion::Pal, "Europe (PAL)"),
    (SaveRegion::Usa, "America"),
    (SaveRegion::JpIntl, "Japan, International"),
    (SaveRegion::Jp, "Japan"),
    (SaveRegion::KoreaIntl, "Korea"),
];
const ON_OFF: [&str; 2] = ["No", "Yes"];

/// Windows over the page. The last one is on top.
#[derive(Clone, PartialEq)]
enum Over {
    Places,
    Story,
    Member,
    RawItems,
    Gear(usize),
    Ability(usize, usize),
    NewGear,
    Grid,
    NodeKind(usize),
    Changes,
    Backups,
    Quit,
    Conflict(usize, usize),
    Leave(PathBuf),
}

enum Then {
    Nothing,
    Close,
    Open(Over),
    Say(String),
    Save { force: Option<(usize, usize)> },
    Quit,
    Reload(usize),
    Forget(PathBuf),
    Restore(Backup),
}

pub struct FfxSaveEditorApp {
    cards: Vec<Card>,
    current: Option<(usize, usize)>,
    page: usize,
    navs: [Nav; PAGES.len()],
    over: Vec<Over>,
    over_nav: Nav,
    /// Where the cursor was in the windows under the top one
    below: Vec<Nav>,
    /// Result of the last action
    message: String,
    search: String,
    all_places: bool,
    /// Travel also brings the party up to that point of the story
    with_party: bool,
    only_owned: bool,
    member: usize,
    region: Option<usize>,
    was_focused: bool,
    fresh_over: bool,
    pressed: Keys,
    pad: Option<Pad>,
    grid: GridView,
    /// Button of a window that Enter presses
    button: usize,
    quit: bool,
}

impl FfxSaveEditorApp {
    pub fn new(initial: Option<PathBuf>) -> Self {
        let mut app = Self {
            cards: library::discover().iter().map(|p| Card::open(p)).collect(),
            current: None,
            page: 0,
            navs: Default::default(),
            over: Vec::new(),
            over_nav: Nav::default(),
            below: Vec::new(),
            message: String::new(),
            search: String::new(),
            all_places: false,
            with_party: true,
            only_owned: false,
            member: 0,
            region: None,
            was_focused: true,
            fresh_over: false,
            pressed: Keys::default(),
            pad: None,
            grid: GridView::default(),
            button: 0,
            quit: false,
        };
        if let Some(path) = initial {
            app.open(&path);
        }
        app
    }

    pub fn with_pad(mut self, ctx: &egui::Context) -> Self {
        self.pad = Some(Pad::new(ctx.clone()));
        self
    }

    /// Adds a file or folder to the list and chooses its save if there is just one.
    fn open(&mut self, path: &Path) {
        let card = Card::open(path);
        let at = match self.cards.iter().position(|c| c.path == card.path) {
            Some(i) => {
                self.cards[i].refresh();
                i
            }
            None => {
                self.cards.insert(0, card);
                self.current = self.current.map(|(c, s)| (c + 1, s));
                0
            }
        };
        let card = &self.cards[at];
        if let Some(problem) = &card.problem {
            self.message = format!("{}: {}", tr(&card.title), tr(problem));
            return;
        }
        library::add_recent(&card.path);
        self.message = match card.slots.len() {
            0 => say("{} has no Final Fantasy X saves.", &[&card.title]),
            1 => say("Opened {}.", &[&card.title]),
            n => say("Opened {} with {} saves.", &[&card.title, &n]),
        };
        if card.slots.len() == 1 {
            self.choose(at, 0);
        } else {
            self.page = 0;
        }
    }

    fn choose(&mut self, card: usize, slot: usize) {
        self.current = Some((card, slot));
        self.page = 1;
        self.navs = Default::default();
        self.region = None;
    }

    fn slot(&self) -> Option<&Slot> {
        let (c, s) = self.current?;
        self.cards.get(c)?.slots.get(s)
    }

    fn slot_mut(&mut self) -> Option<&mut Slot> {
        let (c, s) = self.current?;
        self.cards.get_mut(c)?.slots.get_mut(s)
    }

    /// Reads cards again after another program may have written them, and keeps the choice.
    fn refresh(&mut self) {
        let chosen = self.current.and_then(|(c, _)| Some((c, self.slot()?.dir_name.clone())));
        for path in library::discover() {
            if !self.cards.iter().any(|c| c.path == path) {
                self.cards.push(Card::open(&path));
            }
        }
        for card in &mut self.cards {
            card.refresh();
        }
        self.current = chosen.and_then(|(c, name)| Some((c, self.cards[c].slots.iter().position(|s| s.dir_name == name)?)));
        if self.current.is_none() {
            self.page = 0;
        }
    }

    fn unsaved(&self) -> usize {
        self.cards.iter().flat_map(|c| &c.slots).filter(|s| s.changed()).count()
    }

    /// Writes every changed save. Returns whether all of them are on disk now.
    fn save(&mut self, force: Option<(usize, usize)>) -> bool {
        let mut done = 0;
        for c in 0..self.cards.len() {
            for s in 0..self.cards[c].slots.len() {
                let broken = self.current == Some((c, s)) && self.cards[c].slots[s].broken;
                if !self.cards[c].slots[s].changed() && !broken {
                    continue;
                }
                match self.cards[c].store(s, force == Some((c, s))) {
                    Ok(()) => done += 1,
                    Err(e) if e.downcast_ref::<ChangedOnDisk>().is_some() => {
                        self.show(Over::Conflict(c, s));
                        return false;
                    }
                    Err(e) => {
                        self.message = say("Not saved: {}", &[&tr(&format!("{e:#}"))]);
                        return false;
                    }
                }
            }
        }
        if done > 0 {
            self.message = tr("Saved. The version before it is under Saves, Backups.").into();
        }
        true
    }

    fn show(&mut self, over: Over) {
        let nav = std::mem::take(&mut self.over_nav);
        if self.over.is_empty() {
            self.below.clear();
        } else {
            self.below.push(nav);
        }
        self.over.push(over);
        self.search.clear();
        self.fresh_over = true;
        // Dialogs start on what they are about; the others have nothing to press but Close.
        self.button = match self.over.last() {
            Some(Over::Quit | Over::Conflict(..) | Over::Changes) => 2,
            Some(Over::Leave(_)) => 1,
            _ => 0,
        };
    }

    fn act(&mut self, then: Then) {
        match then {
            Then::Nothing => {}
            Then::Close => {
                self.over.pop();
                self.over_nav = self.below.pop().unwrap_or_default();
                self.over_nav.scroll = true;
            }
            Then::Open(over) => {
                if over == Over::Grid {
                    self.grid = GridView::open(self.member);
                }
                self.show(over);
            }
            Then::Say(s) => self.message = s,
            Then::Save { force } => {
                let leaving = self.over.contains(&Over::Quit);
                self.over.clear();
                self.quit |= self.save(force) && leaving;
            }
            Then::Quit => self.quit = true,
            Then::Reload(c) => {
                self.over.clear();
                let path = self.cards[c].path.clone();
                self.cards[c] = Card::open(&path);
                self.current = None;
                self.page = 0;
                self.message = tr("Read again from the disk.").into();
            }
            Then::Forget(path) => {
                self.over.clear();
                library::forget_recent(&path);
                self.cards.retain(|c| c.path != path);
                self.current = None;
                self.page = 0;
            }
            Then::Restore(b) => {
                self.over.clear();
                match library::restore(&b) {
                    Ok(()) => {
                        if let Some(c) = self.cards.iter().position(|c| b.path.starts_with(&c.path)) {
                            let path = self.cards[c].path.clone();
                            self.cards[c] = Card::open(&path);
                            self.current = None;
                        }
                        self.page = 0;
                        self.message = say("Back to the version from: {}.", &[&library::ago(b.time)]);
                    }
                    Err(e) => self.message = say("Not restored: {}", &[&tr(&format!("{e:#}"))]),
                }
            }
        }
    }

    fn keys(&mut self, ctx: &egui::Context, keys: Keys) {
        if keys.escape && !self.over.is_empty() {
            self.act(Then::Close);
        }
        if keys.page != 0 && self.over.is_empty() && self.slot().is_some() {
            self.page = (self.page as i64 + keys.page).rem_euclid(PAGES.len() as i64) as usize;
        }
        use egui::{Key, KeyboardShortcut, Modifiers};
        let pressed = |m, k| ctx.input_mut(|i| i.consume_shortcut(&KeyboardShortcut::new(m, k)));
        if pressed(Modifiers::COMMAND, Key::S) {
            self.act(Then::Save { force: None });
        }
        if pressed(Modifiers::COMMAND, Key::O) {
            self.ask_file();
        }
        if !ctx.wants_keyboard_input() {
            if pressed(Modifiers::COMMAND | Modifiers::SHIFT, Key::Z) || pressed(Modifiers::COMMAND, Key::Y) {
                self.slot_mut().map(Slot::redo);
            } else if pressed(Modifiers::COMMAND, Key::Z) {
                self.slot_mut().map(Slot::undo);
            }
        }
        let dropped: Vec<_> = ctx.input(|i| i.raw.dropped_files.iter().filter_map(|f| f.path.clone()).collect());
        for path in dropped {
            self.over.clear();
            self.open(&path);
        }
    }

    fn ask_file(&mut self) {
        let dialog = rfd::FileDialog::new().set_title(tr("A save or a memory card"));
        if let Some(path) = dialog.pick_file() {
            self.open(&path);
        }
    }
}

impl eframe::App for FfxSaveEditorApp {
    fn raw_input_hook(&mut self, ctx: &egui::Context, raw: &mut egui::RawInput) {
        self.pressed = Keys::take(ctx, raw);
    }

    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        let focused = ctx.input(|i| i.focused);
        if focused && !self.was_focused {
            self.refresh();
        }
        self.was_focused = focused;
        let mut keys = std::mem::take(&mut self.pressed);
        if let Some(pad) = &self.pad {
            let pressed = pad.take(focused);
            keys = keys.with(pressed.keys);
            if pressed.save {
                self.act(Then::Save { force: None });
            }
            if pressed.undo {
                self.slot_mut().map(Slot::undo);
            }
        }
        self.keys(ctx, keys);

        let before = self.slot().map(|s| s.save.raw.clone());
        let was = self.current;
        let (page_keys, over_keys) = if self.over.is_empty() { (keys, Keys::default()) } else { (Keys::default(), keys) };
        let then = egui::CentralPanel::default()
            .frame(egui::Frame::NONE)
            .show(ctx, |ui| self.screen(ui, page_keys))
            .inner;
        self.act(then);
        if let Some(over) = self.over.last().cloned() {
            let then = self.window(ctx, over, over_keys);
            self.act(then);
        }
        if let (Some(before), true) = (before, was == self.current) {
            if let Some(slot) = self.slot_mut() {
                slot.remember(before);
            }
        }

        if ctx.input(|i| i.viewport().close_requested()) && !self.quit && self.unsaved() > 0 {
            ctx.send_viewport_cmd(egui::ViewportCommand::CancelClose);
            if !self.over.contains(&Over::Quit) {
                self.show(Over::Quit);
            }
        } else if self.quit {
            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
        }
    }
}

/* ---- the screen ---- */

impl FfxSaveEditorApp {
    fn screen(&mut self, ui: &mut Ui, keys: Keys) -> Then {
        let all = ui.max_rect();
        let p = ui.painter().clone();
        let mut then = Then::Nothing;
        let across = |top: f32, height: f32| Rect::from_min_size(pos2(all.left(), top), vec2(all.width(), height));

        look::background(&p, all);
        look::stroke(&p, across(all.top(), 17.0), look::BAND, look::BAND, 0.0, 0.0, 0);
        let help = Rect::from_min_size(all.min + vec2(0.0, 11.0), vec2(all.width() - 72.0, 42.0));
        look::stroke(&p, help, look::BLACK, look::BLACK, 0.0, 110.0, 4);
        look::text(&p, all.min + vec2(22.0, 19.0), Align2::LEFT_CENTER, 12.0, "HELP", look::TEAL, 80.0);
        let nav = &self.navs[self.page];
        let line = if nav.help.is_empty() { PAGE_HELP[self.page] } else { &nav.help };
        look::text(&p, all.min + vec2(52.0, 36.0), Align2::LEFT_CENTER, 18.0, line, look::WHITE, all.width() - 190.0);

        let band = Rect::from_min_max(all.min + vec2(86.0, 62.0), pos2(all.right() - 40.0, all.top() + 99.0));
        let dark = egui::Color32::from_rgb(31, 31, 33);
        look::stroke(&p, band, dark, dark, 26.0, 0.0, 6);
        let names = if self.slot().is_some() { &PAGES[..] } else { &PAGES[..1] };
        let page = look::tabs(ui, &p, band.shrink2(vec2(8.0, 0.0)), names, self.page, 18.0);
        self.page = page;

        // Which save this is about
        let bar = across(all.top() + 107.0, 27.0);
        look::stroke(&p, bar, look::NAVY, look::NAVY, 0.0, 0.0, 0);
        if let Some((slot, card)) = self.slot().zip(self.current.map(|(c, _)| &self.cards[c])) {
            let left = pos2(bar.left() + 22.0, bar.center().y);
            let name = say("{}, slot {}", &[&tr(&card.title), &(slot.index as u32 + 1)]);
            let w = look::text(&p, left, Align2::LEFT_CENTER, 15.0, &name, look::GOLD, bar.width() * 0.4);
            let at = left + vec2(w + 18.0, 0.0);
            look::text(&p, at, Align2::LEFT_CENTER, 15.0, &slot.summary(), look::WHITE, bar.width() * 0.5);
            if slot.changed() {
                let r = Rect::from_min_max(pos2(bar.right() - 190.0, bar.top()), bar.max);
                let response = ui.interact(r, ui.id().with("changes"), egui::Sense::click());
                let color = if response.hovered() { look::WHITE } else { look::GOLD };
                look::text(&p, r.right_center() - vec2(16.0, 0.0), Align2::RIGHT_CENTER, 15.0, "Not saved yet - see changes", color, 220.0);
                if response.clicked() {
                    then = Then::Open(Over::Changes);
                }
            }
        }

        let foot = Rect::from_min_max(pos2(all.left(), all.bottom() - 34.0), all.max);
        let side = Rect::from_min_max(pos2(all.right() - 38.0, bar.bottom()), pos2(all.right() - 10.0, foot.top()));
        look::stroke(&p, side, look::NAVY, look::NAVY, 0.0, 0.0, 0);
        look::stroke(&p, foot, look::BLACK, look::BLACK, 0.0, 0.0, 0);
        let hints = "Arrows select and change   Shift x10   Tab page   Enter confirm";
        let w = look::text(&p, foot.left_center() + vec2(22.0, 0.0), Align2::LEFT_CENTER, 14.0, hints, look::GREY, 460.0);
        let right = foot.right_center() - vec2(18.0, 0.0);
        look::text(&p, right, Align2::RIGHT_CENTER, 15.0, &self.message, look::GOLD, all.width() - w - 70.0);

        let buttons = foot.top() - 46.0;
        let each = (side.left() - 36.0 - 2.0 * 24.0) / 3.0;
        let place = |i: f32| Rect::from_min_size(pos2(all.left() + 36.0 + i * (each + 24.0), buttons), vec2(each - 12.0, 34.0));
        if look::button(ui, place(0.0), "Open a file...", look::WHITE, true, 0) {
            self.ask_file();
        }
        let can_undo = self.slot().is_some_and(Slot::can_undo);
        if look::button(ui, place(1.0), "Undo", look::WHITE, can_undo, 1) {
            self.slot_mut().map(Slot::undo);
        }
        let repair = self.slot().is_some_and(|s| s.broken);
        let (name, color) = match self.unsaved() {
            0 if repair => (tr("Repair").to_string(), look::GOLD),
            0 => (tr("Saved").to_string(), look::WHITE),
            1 => (tr("Save").to_string(), look::GOLD),
            n => (say("Save {} saves", &[&n]), look::GOLD),
        };
        if look::button(ui, place(2.0), &name, color, self.unsaved() > 0 || repair, 2) {
            then = Then::Save { force: None };
        }

        let body = Rect::from_min_max(pos2(all.left(), bar.bottom() + 6.0), pos2(side.right() - 7.0, buttons - 10.0));
        let mut nav = std::mem::take(&mut self.navs[page]);
        let help = nav.help.clone();
        nav.begin(keys);
        ui.allocate_new_ui(egui::UiBuilder::new().max_rect(body), |ui| {
            egui::ScrollArea::vertical().id_salt(("page", page)).auto_shrink(false).show(ui, |ui| {
                ui.add_space(4.0);
                ui.set_width(side.left() - all.left() - 4.0);
                let mut rows = Rows { ui, nav: &mut nav };
                let got = match page {
                    0 => self.page_saves(&mut rows),
                    1 => self.page_story(&mut rows),
                    2 => self.page_party(&mut rows),
                    3 => self.page_items(&mut rows),
                    4 => self.page_equipment(&mut rows),
                    5 => self.page_collection(&mut rows),
                    _ => self.page_copy(&mut rows),
                };
                if !matches!(got, Then::Nothing) {
                    then = got;
                }
            });
        });
        if help != nav.help {
            ui.ctx().request_repaint();
        }
        // Choosing a save starts all pages afresh.
        if self.page == page {
            self.navs[page] = nav;
        }
        then
    }

    fn page_saves(&mut self, rows: &mut Rows) -> Then {
        let mut then = Then::Nothing;
        let mut chosen = None;
        for (c, card) in self.cards.iter().enumerate() {
            let small = card.path.to_string_lossy();
            rows.heading(&card.title, &small);
            if let Some(problem) = &card.problem {
                if rows.line("No saves can be read", problem, "Choose it to take it off the list.", false) {
                    then = Then::Open(Over::Leave(card.path.clone()));
                }
            } else if card.slots.is_empty() {
                rows.line("No saves of Final Fantasy X", "", "Saves made here will appear by themselves.", false);
            }
            for (s, slot) in card.slots.iter().enumerate() {
                let name = format!("{:>2}   {}", slot.index as u32 + 1, tr(area_name(slot.save.location().area)));
                let state = tr(if slot.broken { "damaged" } else if slot.changed() { "not saved" } else { "" });
                let gil = library::thousands(slot.save.gil() as i64);
                let small = format!("{state}   {}   {gil} gil", format_play_time(slot.save.play_seconds()));
                let help = if slot.broken {
                    "The checksum is wrong, so the game refuses this save. Open it and choose Repair."
                } else {
                    "Enter or a click opens this save."
                };
                if rows.line(&name, &small, help, self.current == Some((c, s))) {
                    chosen = Some((c, s));
                }
            }
        }
        if self.cards.is_empty() {
            rows.heading("No saves found", "ffx-pc and PCSX2 are looked for by themselves");
        }
        rows.heading("More", "");
        if rows.line("Open a file...", ".ps2  .psu  ffx_000", "A memory card or a single save. Files can also be dropped on this window.", false) {
            self.ask_file();
        }
        if rows.line("Open a folder...", "memory card as a folder", "The card folder of ffx-pc, or a folder card of PCSX2.", false) {
            if let Some(path) = rfd::FileDialog::new().pick_folder() {
                self.open(&path);
            }
        }
        if rows.line("Backups...", "", "Every file is copied here before it is changed. Go back to any of them.", false) {
            then = Then::Open(Over::Backups);
        }
        let mut language = words::language();
        if rows.choice("Language", "Names from the game stay as they are.", &mut language, &LANGUAGES) {
            words::set_language(language);
            library::keep_language();
        }
        if let Some((c, s)) = chosen {
            self.choose(c, s);
        }
        then
    }

    fn page_story(&mut self, rows: &mut Rows) -> Then {
        let mut then = Then::Nothing;
        let Some(slot) = self.slot_mut() else {
            return then;
        };
        let japanese = slot.japanese();
        let save = &mut slot.save;
        if !japanese {
            let mut name = save.tidus_name();
            if rows.edit("Name", "What the main character is called.", &mut name, "Tidus", false) {
                save.set_tidus_name(&name);
            }
        } else {
            rows.info("Name", JAPANESE, "Japanese");
        }
        let mut gil = save.gil() as i64;
        if rows.number("Gil", "Money. Click the number to type.", &mut gil, Number::new(0..=999_999_999).max(99_999_999)) {
            save.set_gil(gil as i32);
        }
        let place = area_name(save.location().area).to_string();
        if rows.action("Place", "Where the game goes on. Choose to travel somewhere else.", &place) {
            then = Then::Open(Over::Places);
        }
        let seconds = save.play_seconds();
        let mut hours = (seconds / 3600) as i64;
        if rows.number("Hours played", "Shown in the list of saves.", &mut hours, Number::new(0..=999).unit(" h")) {
            save.set_play_seconds(hours as i32 * 3600 + seconds % 3600);
        }
        let mut minutes = (seconds % 3600 / 60) as i64;
        if rows.number("Minutes", "The rest of the time played.", &mut minutes, Number::new(0..=59).unit(" min")) {
            save.set_play_seconds(seconds / 3600 * 3600 + minutes as i32 * 60 + seconds % 60);
        }
        rows.space();
        if rows.action("More...", "Story progress, battles and the exact location, for those who know what they do.", "Advanced") {
            then = Then::Open(Over::Story);
        }
        then
    }

    fn page_party(&mut self, rows: &mut Rows) -> Then {
        let mut then = Then::Nothing;
        // Characters in one band, aeons in the other; the band without the chosen one has none (99).
        let mut member = self.member;
        let (person, aeon) = if member < 8 { (member, 99) } else { (99, member - 8) };
        let short: Vec<&str> = CHARACTER_NAMES[8..].iter().map(|n| n.trim_end_matches(" (Magus)")).collect();
        let new_person = rows.chips(&CHARACTER_NAMES[..8], person);
        let new_aeon = rows.chips(&short, aeon);
        if new_person != person {
            member = new_person;
        } else if new_aeon != aeon {
            member = new_aeon + 8;
        }
        self.member = member;
        let Some(slot) = self.slot_mut() else {
            return then;
        };
        let save = &mut slot.save;
        let mut m = save.party_member(member);
        let who = CHARACTER_NAMES[member];
        rows.ui.push_id(member, |ui| {
            let rows = &mut Rows { ui, nav: &mut *rows.nav };
            let mut changed = false;
            let mut inside = m.in_party();
            let help = if member < 8 { "Who is not in the party cannot fight." } else { "Whether Yuna can call this aeon." };
            if rows.switch(if member < 8 { "In the party" } else { "Can be called" }, help, &mut inside, ON_OFF) {
                save.set_in_party(member, inside);
                if save.party_member(member).in_party() != inside {
                    then = Then::Say(tr("Someone has to stay in the party.").into());
                }
            }
            if member < GRID_PEOPLE {
                let count = say("{} activated", &[&save.activated(member)]);
                if rows.action("Sphere Grid", "The nodes that make this character stronger and teach abilities.", &count) {
                    then = Then::Open(Over::Grid);
                }
            }
            let (most_hp, most_mp) = save.limits(member);
            let mut hp = m.max_hp as i64;
            let limit = Number::new(1..=most_hp as i64).max(most_hp as i64);
            if rows.number("HP", "Hit points when healthy. Above 9,999 only with Break HP Limit on the equipment.", &mut hp, limit) {
                save.set_full_hp(member, hp as i32);
            }
            let mut mp = m.max_mp as i64;
            let limit = Number::new(0..=most_mp as i64).max(most_mp as i64);
            if rows.number("MP", "Magic points when rested. Above 999 only with Break MP Limit on the equipment.", &mut mp, limit) {
                save.set_full_mp(member, mp as i32);
            }
            for (i, (name, help)) in STATS.iter().enumerate() {
                let mut v = m.stats[i] as i64;
                if rows.number(name, help, &mut v, Number::new(0..=255).max(255)) {
                    save.set_stat(member, i, v as u8);
                }
            }
            if member < 8 {
                let mut v = m.sphere_levels as i64;
                if rows.number("Sphere levels", "Moves left on the Sphere Grid.", &mut v, Number::new(0..=99).max(99)) {
                    m.sphere_levels = v as u8;
                    changed = true;
                }
            }
            let full = m.overdrive_max.max(1);
            let mut v = m.overdrive as i64 * 100 / full as i64;
            if rows.number("Overdrive", "How full the gauge is.", &mut v, Number::new(0..=100).max(100).unit(" %")) {
                m.overdrive = (v * full as i64 / 100) as u8;
                changed = true;
            }
            if changed {
                save.set_party_member(&m);
            }
            rows.space();
            if rows.action("Heal everyone", "Full HP and MP for the whole party and all aeons.", "Now") {
                save.heal_all();
                then = Then::Say(tr("Everyone is healthy.").into());
            }
            if rows.action("Full strength", "Every value of this character as high as it goes.", who) {
                save.max_member(member);
                then = Then::Say(say("{} is at full strength.", &[&who]));
            }
            if rows.action("Full strength for all", "The seven characters, and 99,999,999 gil.", "Whole party") {
                save.max_party();
                then = Then::Say(tr("The whole party is at full strength.").into());
            }
            if rows.action("More...", "Overdrive modes, AP, records and flags.", "Advanced") {
                then = Then::Open(Over::Member);
            }
        });
        then
    }

    fn page_items(&mut self, rows: &mut Rows) -> Then {
        let mut then = Then::Nothing;
        let mut search = std::mem::take(&mut self.search);
        let mut owned = self.only_owned;
        rows.edit("Find", "Type a part of the name.", &mut search, "all items", false);
        rows.switch("Show", "All items of the game, or only what the party has.", &mut owned, ["Everything", "Owned"]);
        self.only_owned = owned;
        let wanted = search.to_lowercase();
        self.search = search;
        if let Some(slot) = self.slot_mut() {
            let save = &mut slot.save;
            let list: Vec<u16> = (0..ITEMS.len() as u16)
                .map(|i| ITEM_BASE + i)
                .filter(|&id| item_name(id).to_lowercase().contains(&wanted) && (!owned || save.item_count(id) > 0))
                .collect();
            rows.tiles(list.len(), 2, |rows, i, r| {
                let id = list[i];
                let mut n = save.item_count(id) as i64;
                if rows.tile_number(r, item_name(id), "How many the party has, up to 99.", &mut n, Number::new(0..=99)) {
                    save.set_item_count(id, n as u8);
                }
            });
            if list.is_empty() {
                rows.heading("Nothing here", if owned { "Show everything to add items." } else { "No item has this in its name." });
            }
            rows.space();
            if rows.action("99 of each", "What is used in battle: potions, grenades, gems and so on.", "Battle items") {
                save.fill_common_items();
                then = Then::Say(tr("99 of each battle item.").into());
            }
            if rows.action("99 of everything", "All 112 items of the game, spheres included.", "All items") {
                save.fill_all_items();
                then = Then::Say(tr("99 of all 112 items.").into());
            }
            if rows.action("More...", "The slots of the inventory as they are stored.", "Advanced") {
                then = Then::Open(Over::RawItems);
            }
        }
        then
    }

    fn page_equipment(&mut self, rows: &mut Rows) -> Then {
        let mut then = Then::Nothing;
        let Some(slot) = self.slot() else {
            return then;
        };
        if rows.action("New...", "Adds a weapon or armour with four free slots.", "Weapon or armour") {
            then = Then::Open(Over::NewGear);
        }
        rows.space();
        let mut any = false;
        for i in 0..EQUIPMENT_COUNT {
            let e = slot.save.equipment(i);
            // The aeons' own equipment and what the menus of the game hide is left out here.
            if e.occupied == 0 || e.owner >= 7 || e.flags & 2 != 0 {
                continue;
            }
            any = true;
            let owner = CHARACTER_NAMES[e.owner as usize];
            let label = format!("{owner}, {}", e.title());
            let names: Vec<_> = e.abilities.iter().filter_map(|&a| ability_name(a)).collect();
            let mut value = if names.is_empty() { tr("No abilities").to_string() } else { names.join(", ") };
            let free = (e.slots as usize).saturating_sub(names.len());
            if free > 0 {
                value += &format!("   {}", say("+{} free", &[&free]));
            }
            let help = if e.equipped_by == e.owner { "Worn at the moment. Choose to change it." } else { "Choose to change it." };
            if rows.action(&label, help, &value) {
                then = Then::Open(Over::Gear(i));
            }
        }
        if !any {
            rows.heading("Nothing yet", "The party has no equipment that can be seen in the menus.");
        }
        then
    }

    fn page_collection(&mut self, rows: &mut Rows) -> Then {
        let mut then = Then::Nothing;
        let Some(slot) = self.slot_mut() else {
            return then;
        };
        let save = &mut slot.save;
        let mut mask = save.al_bhed_flags();
        rows.heading("Al Bhed primers", &say("{} of 26. Each one translates a letter.", &[&mask.count_ones()]));
        rows.tiles(26, 4, |rows, i, r| {
            let mut have = mask & (1 << i) != 0;
            let name = say("{}   letter {}", &[&(i + 1), &((b'A' + i as u8) as char)]);
            if rows.tile_switch(r, &name, "Underlined primers have been found.", &mut have) {
                mask ^= 1 << i;
                save.set_al_bhed_flags(mask);
            }
        });
        if rows.action("All primers", "Understand every word of Al Bhed.", "Learn the language") {
            save.unlock_all_al_bhed();
            then = Then::Say(tr("All 26 primers found.").into());
        }
        // The primers have their own bits among the key items.
        let keys: Vec<usize> = (0..KEY_ITEMS.len()).filter(|i| !(4..30).contains(i) && !KEY_ITEMS[*i].is_empty()).collect();
        let have = keys.iter().filter(|&&i| save.key_item(i)).count();
        rows.heading("Key items", &say("{} of {}. The story may still expect to hand them out.", &[&have, &keys.len()]));
        rows.tiles(keys.len(), 3, |rows, i, r| {
            let mut have = save.key_item(keys[i]);
            if rows.tile_switch(r, KEY_ITEMS[keys[i]], "Underlined key items are in the bag.", &mut have) {
                save.set_key_item(keys[i], have);
            }
        });
        then
    }

    fn page_copy(&mut self, rows: &mut Rows) -> Then {
        let mut then = Then::Nothing;
        let Some(slot) = self.slot() else {
            return then;
        };
        let mut copy = FfxSave { raw: slot.save.raw.clone(), hd_trailer: slot.save.hd_trailer.clone() };
        let own = REGIONS.iter().position(|r| r.0 == slot.region).unwrap_or(0);
        let mut region = self.region.unwrap_or(own);
        let names = REGIONS.map(|r| r.1);
        rows.choice("Game version", "The version of the disc that will read the copy. Each sees only its own saves.", &mut region, &names);
        self.region = Some(region);
        let region = REGIONS[region].0;
        rows.space();

        let help = "Adds a copy in a free slot. Nothing is overwritten.";
        let mut target = None;
        let game = library::game_card();
        if let Some(game) = game.filter(|g| !self.cards.iter().any(|c| c.path == *g)) {
            if rows.action("This game (ffx-pc)", help, "Copy") {
                target = std::fs::create_dir_all(&game).is_ok().then_some(game);
            }
        }
        for card in self.cards.iter().filter(|c| c.kind != CardKind::Single && c.problem.is_none()) {
            if rows.action(&card.title, help, "Copy") {
                target = Some(card.path.clone());
            }
        }
        if rows.action("Another card...", "A .ps2 card image. An emulator has to have formatted it.", "Choose a file") {
            target = rfd::FileDialog::new().add_filter("Memory card", &["ps2", "mcd", "mc2", "bin"]).pick_file();
        }
        if rows.action("Another folder...", "A folder that serves as a memory card.", "Choose a folder") {
            target = rfd::FileDialog::new().pick_folder();
        }
        if rows.action("FFX HD Remaster", "A file such as ffx_001 for the PC version of the remaster.", "Save as...") {
            if let Some(path) = rfd::FileDialog::new().set_file_name("ffx_001").save_file() {
                let done = library::backup(&path).and_then(|_| write_hd_save(&path, &mut copy));
                then = Then::Say(match done {
                    Ok(()) => say("Copied to {}.", &[&path.display()]),
                    Err(e) => say("Not copied: {}", &[&tr(&format!("{e:#}"))]),
                });
            }
        }
        rows.heading("Advanced", "");
        if rows.action("Text file (JSON)", "All values in a form that scripts and people can read.", "Save as...") {
            if let Some(path) = rfd::FileDialog::new().set_file_name("ffx-save.json").save_file() {
                let done = serde_json::to_string_pretty(&copy.to_snapshot_json())
                    .map_err(anyhow::Error::from)
                    .and_then(|s| Ok(std::fs::write(&path, s)?));
                then = Then::Say(match done {
                    Ok(()) => say("Written to {}.", &[&path.display()]),
                    Err(e) => say("Not written: {}", &[&tr(&format!("{e:#}"))]),
                });
            }
        }
        if rows.action("From a text file", "Puts the values of such a file into this save. Undo takes them back.", "Open...") {
            if let Some(path) = rfd::FileDialog::new().add_filter("JSON", &["json"]).pick_file() {
                let read = || -> Result<SaveSnapshotJson> { Ok(serde_json::from_str(&std::fs::read_to_string(&path)?)?) };
                then = Then::Say(match (read(), self.slot_mut()) {
                    (Ok(values), Some(slot)) => {
                        let index = slot.save.slot();
                        slot.save.apply_snapshot_json(&values);
                        slot.save.set_slot(index);
                        tr("The values are in this save now.").into()
                    }
                    (Err(e), _) => say("Not read: {}", &[&tr(&format!("{e:#}"))]),
                    _ => String::new(),
                });
            }
        }
        if let Some(path) = target {
            let known = self.cards.iter().position(|c| c.path == path);
            // add_copy reads the card again, which would drop what is not saved on it.
            let c = known.unwrap_or_else(|| {
                self.cards.push(Card::open(&path));
                self.cards.len() - 1
            });
            if self.cards[c].changed() {
                return Then::Say(tr("Save first: this card has changes that are not saved.").into());
            }
            let chosen = self.slot().map(|s| s.dir_name.clone());
            then = Then::Say(match self.cards[c].add_copy(&copy, region) {
                Ok(i) => say("Copied to {}, slot {}.", &[&tr(&self.cards[c].title), &(i as u32 + 1)]),
                Err(e) => say("Not copied: {}", &[&tr(&format!("{e:#}"))]),
            });
            if let Some((card, slot)) = self.current.as_mut().filter(|(card, _)| *card == c) {
                *slot = self.cards[*card].slots.iter().position(|s| Some(&s.dir_name) == chosen.as_ref()).unwrap_or(0);
            }
        }
        then
    }
}

/* ---- windows over it ---- */

impl FfxSaveEditorApp {
    fn window(&mut self, ctx: &egui::Context, over: Over, keys: Keys) -> Then {
        let screen = ctx.screen_rect();
        let small = matches!(over, Over::Quit | Over::Conflict(..) | Over::Leave(_));
        let height = if small { 250.0 } else { screen.height() - 110.0 };
        let size = vec2((screen.width() - 120.0).min(if small { 720.0 } else { 900.0 }), height);
        let (title, buttons): (&str, &[&str]) = match &over {
            Over::Places => ("Travel", &["Close"]),
            Over::Story => ("Story, advanced", &["Close"]),
            Over::Member => (CHARACTER_NAMES[self.member], &["Close"]),
            Over::RawItems => ("Inventory slots", &["Close"]),
            Over::Gear(_) => ("Equipment", &["Close"]),
            Over::Ability(..) => ("Ability", &["Close"]),
            Over::NewGear => ("New equipment", &["Close"]),
            Over::Grid => ("Sphere Grid", &["Close", "Start again", "Whole grid", "10 more nodes"]),
            Over::NodeKind(_) => ("What the node holds", &["Close"]),
            Over::Changes => ("Changes that are not saved", &["Keep", "Take all back", "Save"]),
            Over::Backups => ("Backups", &["Close"]),
            Over::Quit => ("Save the changes?", &["Stay", "Do not save", "Save"]),
            Over::Conflict(..) => ("Changed by another program", &["Cancel", "Read it again", "Overwrite"]),
            Over::Leave(_) => ("Take it off the list?", &["Keep", "Take off"]),
        };
        let mut then = Then::Nothing;
        let mut nav = std::mem::take(&mut self.over_nav);
        nav.begin(keys);
        let fresh = std::mem::take(&mut self.fresh_over);
        let response = egui::Modal::new(egui::Id::new(("over", self.over.len())))
            .frame(egui::Frame::NONE)
            .backdrop_color(egui::Color32::from_black_alpha(120))
            .show(ctx, |ui| {
                let (r, _) = ui.allocate_exact_size(size, egui::Sense::hover());
                let p = ui.painter().clone();
                look::background(&p, r);
                let top = Rect::from_min_size(r.min, vec2(r.width(), 12.0));
                look::stroke(&p, top, look::BAND, look::BAND, 0.0, 0.0, 0);
                let head = Rect::from_min_size(r.min + vec2(0.0, 8.0), vec2(r.width() - 70.0, 54.0));
                look::stroke(&p, head, look::BLACK, look::BLACK, 0.0, 110.0, 3);
                look::text(&p, head.min + vec2(22.0, 16.0), Align2::LEFT_CENTER, 17.0, title, look::TEAL, r.width() - 200.0);
                if over == Over::Grid {
                    nav.help = "Arrows walk, Enter activates, Tab goes to the next character. The wheel zooms.".into();
                }
                look::text(&p, head.min + vec2(22.0, 38.0), Align2::LEFT_CENTER, 15.0, &nav.help, look::WHITE, r.width() - 170.0);

                let foot = r.bottom() - 46.0;
                let each = ((r.width() - 60.0) / buttons.len() as f32).min(260.0);
                // Left and right choose the button where no row wants them.
                let chooses = small || over == Over::Changes;
                if chooses && keys.side != 0 {
                    self.button = (self.button as i64 + keys.side.signum()).clamp(0, buttons.len() as i64 - 1) as usize;
                }
                for (i, name) in buttons.iter().enumerate() {
                    let x = r.right() - 24.0 - each * (buttons.len() - i) as f32;
                    let place = Rect::from_min_size(pos2(x + 16.0, foot), vec2(each - 16.0, 34.0));
                    let last = i + 1 == buttons.len() && buttons.len() > 1;
                    let color = if last { look::GOLD } else { look::WHITE };
                    let chosen = chooses && self.button == i;
                    let pressed = look::button(ui, place, name, color, true, 10 + i as i32);
                    if chosen {
                        look::cursor(ui.painter(), pos2(place.left() + 8.0, place.center().y));
                    }
                    if pressed || chosen && keys.enter {
                        then = match (&over, i) {
                            (_, 0) => Then::Close,
                            (Over::Changes, 1) => {
                                self.slot_mut().map(Slot::revert);
                                Then::Close
                            }
                            (Over::Changes | Over::Quit, 2) => Then::Save { force: None },
                            (Over::Quit, _) => Then::Quit,
                            (Over::Conflict(c, _), 1) => Then::Reload(*c),
                            (Over::Conflict(c, s), _) => Then::Save { force: Some((*c, *s)) },
                            (Over::Leave(path), _) => Then::Forget(path.clone()),
                            (Over::Grid, _) => {
                                let person = self.grid.person;
                                if let Some(slot) = self.slot_mut() {
                                    match i {
                                        1 => slot.save.reset_grid(person),
                                        2 => slot.save.complete_grid(person),
                                        _ => {
                                            let have = slot.save.advance(person, 0);
                                            slot.save.advance(person, have + 10);
                                        }
                                    }
                                }
                                self.grid.follow();
                                Then::Nothing
                            }
                            _ => Then::Nothing,
                        };
                    }
                }
                let body = Rect::from_min_max(pos2(r.left(), head.bottom() + 8.0), pos2(r.right() - 8.0, foot - 10.0));
                if over == Over::Grid {
                    let got = self.grid_window(ui, body, keys);
                    if !matches!(got, Then::Nothing) {
                        then = got;
                    }
                    return;
                }
                ui.allocate_new_ui(egui::UiBuilder::new().max_rect(body), |ui| {
                    egui::ScrollArea::vertical().id_salt("over").auto_shrink(false).show(ui, |ui| {
                        ui.set_width(body.width() - 22.0);
                        ui.add_space(4.0);
                        let mut rows = Rows { ui, nav: &mut nav };
                        let got = self.window_body(&mut rows, &over, fresh);
                        if !matches!(got, Then::Nothing) {
                            then = got;
                        }
                    });
                });
            });
        self.over_nav = nav;
        // A click beside the window closes it.
        if response.should_close() && !fresh && matches!(then, Then::Nothing) && !ctx.wants_keyboard_input() {
            then = Then::Close;
        }
        then
    }

    fn window_body(&mut self, rows: &mut Rows, over: &Over, fresh: bool) -> Then {
        match over {
            Over::Quit => {
                rows.heading("There are changes that are not in the file yet.", "");
                return Then::Nothing;
            }
            Over::Conflict(..) => {
                rows.heading("This save is not what it was when it was opened.", "");
                rows.heading("Most likely the game has saved in the meantime.", "");
                return Then::Nothing;
            }
            Over::Leave(path) => {
                rows.heading("The file itself stays where it is.", "");
                rows.heading("", &path.to_string_lossy());
                return Then::Nothing;
            }
            Over::Backups => {
                let list = library::backups();
                if list.is_empty() {
                    rows.heading("Nothing here yet", "The first copy is made when you save.");
                }
                for b in list {
                    let name = b.path.file_name().unwrap_or_default().to_string_lossy().into_owned();
                    let small = library::ago(b.time);
                    let help = say("Put it back: {}", &[&b.path.display()]);
                    if rows.line(&name, &small, &help, false) {
                        return Then::Restore(b);
                    }
                }
                return Then::Nothing;
            }
            Over::Places => return self.places(rows, fresh),
            Over::Ability(index, place) => return self.abilities(rows, *index, *place, fresh),
            Over::NewGear => return self.new_gear(rows),
            Over::NodeKind(node) => return self.node_kinds(rows, *node, fresh),
            _ => {}
        }
        let member = self.member;
        let Some(slot) = self.slot_mut() else {
            return Then::Close;
        };
        if *over == Over::Changes {
            for line in slot.changes() {
                rows.line(&line, "", "Undo takes the last one back.", false);
            }
            return Then::Nothing;
        }
        let (japanese, from_japan) = (slot.japanese(), slot.from_japan());
        let save = &mut slot.save;
        match over {
            Over::Story => story_window(rows, save, from_japan),
            Over::Member => member_window(rows, save, member, japanese),
            Over::RawItems => raw_items_window(rows, save),
            Over::Gear(i) => return gear_window(rows, save, *i),
            _ => {}
        }
        Then::Nothing
    }

    fn grid_window(&mut self, ui: &mut Ui, body: Rect, keys: Keys) -> Then {
        let top = Rect::from_min_size(body.min, vec2(body.width(), 34.0));
        let mut person = self.grid.person as i64 + keys.page;
        let names = &CHARACTER_NAMES[..GRID_PEOPLE];
        let p = ui.painter().clone();
        let clicked = look::tabs(ui, &p, top.shrink2(vec2(40.0, 0.0)), names, self.grid.person, 17.0);
        if clicked != self.grid.person {
            person = clicked as i64;
        }
        if person != self.grid.person as i64 {
            self.grid.choose(person.rem_euclid(GRID_PEOPLE as i64) as usize);
            self.member = self.grid.person;
        }
        let Some((c, s)) = self.current else {
            return Then::Close;
        };
        let picture = Rect::from_min_max(pos2(body.left() + 24.0, top.bottom() + 4.0), body.max - vec2(16.0, 0.0));
        let save = &mut self.cards[c].slots[s].save;
        match self.grid.show(ui, picture, save, keys) {
            Wish::Nothing => Then::Nothing,
            Wish::ChangeKind(node) => Then::Open(Over::NodeKind(node)),
            Wish::Toggle(node) => {
                let person = self.grid.person;
                match save.node(node) {
                    Some((kind, _)) if is_lock(kind) => Then::Open(Over::NodeKind(node)),
                    Some((_, who)) => {
                        save.activate(person, node, who & (1 << person) == 0);
                        Then::Nothing
                    }
                    None => Then::Nothing,
                }
            }
        }
    }

    fn node_kinds(&mut self, rows: &mut Rows, node: usize, fresh: bool) -> Then {
        let mut search = std::mem::take(&mut self.search);
        rows.edit("Find", "Type a part of the name.", &mut search, "everything a node can hold", fresh);
        let wanted = search.to_lowercase();
        self.search = search;
        let Some(slot) = self.slot_mut() else {
            return Then::Close;
        };
        let now = slot.save.node(node).map(|n| n.0);
        // The last three rows of the table are unused copies of a lock.
        for kind in (1..NODE_KINDS.len() as u8 - 3).chain([0]) {
            let name = kind_name(kind);
            if name.to_lowercase().contains(&wanted)
                && rows.line(name, "", "Everyone who has activated the node gets the new value.", now == Some(kind))
            {
                slot.save.set_node_kind(node, kind);
                return Then::Close;
            }
        }
        Then::Nothing
    }

    fn new_gear(&mut self, rows: &mut Rows) -> Then {
        let mut made = None;
        for (id, name) in CHARACTER_NAMES[..GRID_PEOPLE].iter().enumerate() {
            for (kind, what) in ["weapon", "armour"].into_iter().enumerate() {
                let label = format!("{name}, {}", tr(what));
                if rows.line(&label, "", "Four free slots. Choose the abilities next.", false) {
                    made = Some((id as u8, kind as u8));
                }
            }
        }
        let (Some((owner, kind)), Some(slot)) = (made, self.slot_mut()) else {
            return Then::Nothing;
        };
        match slot.save.add_equipment(owner, kind) {
            Some(i) => {
                self.over.pop();
                Then::Open(Over::Gear(i))
            }
            None => Then::Say(tr("There is no room: the party has 200 pieces already.").into()),
        }
    }

    fn places(&mut self, rows: &mut Rows, fresh: bool) -> Then {
        let mut all = self.all_places;
        rows.switch("Show", "The stations of the story, or every place that can be loaded.", &mut all, ["Story", "Everything"]);
        self.all_places = all;
        let mut with = self.with_party;
        if !all {
            let help = "Whoever has joined by then comes along, about as strong as usual. Nobody gets weaker.";
            rows.switch("Party", help, &mut with, ["As it is", "As at that point"]);
            self.with_party = with;
        }
        let mut search = std::mem::take(&mut self.search);
        rows.edit("Find", "Type a part of the name.", &mut search, "all places", fresh);
        let wanted = search.to_lowercase();
        self.search = search;
        let Some(slot) = self.slot_mut() else {
            return Then::Close;
        };
        let here = slot.save.location().event_id;
        let mut then = Then::Nothing;
        if !all {
            for p in CHAPTER_PRESETS.iter().filter(|p| p.label.to_lowercase().contains(&wanted)) {
                let story = p.story_progress.map_or(String::new(), |s| say("story {}", &[&s]));
                if rows.line(p.label, &story, "Goes there and sets the story to that point.", p.event_id == here) {
                    slot.save.apply_warp_preset(p);
                    if with {
                        slot.save.party_for(p);
                    }
                    then = Then::Close;
                }
            }
            return then;
        }
        for &(event, map, area) in &EVENTS {
            let name = area_name(area);
            let small = say("event {}   map {}", &[&event, &map]);
            if !name.to_lowercase().contains(&wanted) && !small.contains(&wanted) {
                continue;
            }
            if rows.line(name, &small, "Goes there but leaves the story where it is. Some places expect a certain point of it.", event == here) {
                slot.save.go_to(event, map, 0, area);
                then = Then::Close;
            }
        }
        then
    }

    fn abilities(&mut self, rows: &mut Rows, index: usize, place: usize, fresh: bool) -> Then {
        let mut search = std::mem::take(&mut self.search);
        rows.edit("Find", "Type a part of the name.", &mut search, "all abilities", fresh);
        let wanted = search.to_lowercase();
        self.search = search;
        let Some(slot) = self.slot_mut() else {
            return Then::Close;
        };
        let mut e = slot.save.equipment(index);
        let mut chosen = None;
        if wanted.is_empty() && rows.line("Nothing", "", "Leaves this place free.", e.abilities[place] == SLOT_EMPTY) {
            chosen = Some(SLOT_EMPTY);
        }
        for (i, name) in ABILITIES.iter().enumerate() {
            let id = ABILITY_BASE + i as u16;
            if *name != "-" && name.to_lowercase().contains(&wanted) {
                let twice = e.abilities.iter().enumerate().any(|(p, &a)| p != place && a == id);
                let small = if twice { "already on it" } else { "" };
                if rows.line(name, small, "Puts this ability on the equipment.", e.abilities[place] == id) {
                    chosen = Some(id);
                }
            }
        }
        let Some(id) = chosen else {
            return Then::Nothing;
        };
        e.abilities[place] = id;
        if id != SLOT_EMPTY {
            e.slots = e.slots.max(place as u8 + 1);
        }
        e.rename();
        slot.save.set_equipment(&e);
        slot.save.refresh();
        Then::Close
    }
}

/// A number of the save in a row; for the windows with many of them
macro_rules! value {
    ($rows:expr, $label:expr, $help:expr, $v:expr, $range:expr) => {{
        let mut v = $v as i64;
        let changed = $rows.number($label, $help, &mut v, Number::new($range));
        if changed {
            $v = v as _;
        }
        changed
    }};
}

const JAPANESE: &str = "Japanese names stay as they are. This window cannot write them.";

fn story_window(rows: &mut Rows, save: &mut FfxSave, from_japan: bool) {
    if from_japan {
        let mut english = save.is_english_encoding();
        if rows.switch("Text of the game", "Names that were typed in the other language become unreadable.", &mut english, ["Japanese", "English"]) {
            save.set_english_encoding(english);
        }
    }
    let mut story = save.story_progress();
    if value!(rows, "Story progress", "The counter the scenes look at. It is 42 at the first sphere and 3210 near the end.", story, 0..=9999) {
        save.set_story_progress(story);
    }
    let mut battles = save.battle_count();
    if value!(rows, "Battles fought", "Aeons grow with this number.", battles, 0..=999_999) {
        save.set_battle_count(battles);
    }
    let mut yojimbo = save.yojimbo_compatibility();
    if value!(rows, "Yojimbo's mood", "The higher, the better the attacks he chooses.", yojimbo, 0..=255) {
        save.set_yojimbo_compatibility(yojimbo);
    }
    rows.heading("Exact location", "Travel sets all of it at once");
    let mut l = save.location();
    let mut moved = value!(rows, "Event", "The script of the place. The game goes on at this event.", l.event_id, 0..=999);
    moved |= value!(rows, "Map", "The room. Most events choose it themselves.", l.map, 0..=999);
    moved |= value!(rows, "Entrance", "Where in the room one stands.", l.entry, 0..=255);
    moved |= value!(rows, "Place name", area_name(l.area), l.area, 0..=348);
    if moved {
        save.go_to(l.event_id, l.map, l.entry, l.area);
    }
    rows.heading("File", "");
    let state = if save.checksum_valid() { "Correct" } else { "Written when you save" };
    rows.info("Checksum", "The game refuses a save whose checksum is wrong. Saving always writes the right one.", state);
}

fn member_window(rows: &mut Rows, save: &mut FfxSave, id: usize, japanese: bool) {
    let mut m = save.party_member(id);
    let mut changed = false;
    if (id >= 8 || id == 7) && japanese {
        rows.info("Name", JAPANESE, "Japanese");
    } else if id >= 8 || id == 7 {
        let mut name = save.character_name(id);
        if rows.edit("Name", "The name in the menus and in battle.", &mut name, CHARACTER_NAMES[id], false) {
            save.set_character_name(id, &name);
        }
    }
    if id < 8 {
        let mut mode = (m.overdrive_mode as usize).min(OVERDRIVE_MODES.len() - 1);
        if rows.choice("Overdrive mode", "What fills the gauge.", &mut mode, &OVERDRIVE_MODES) {
            m.overdrive_mode = mode as u8;
            m.learned_mode_mask |= 1 << mode;
            changed = true;
        }
        rows.heading("Overdrive modes learned", "");
        rows.tiles(OVERDRIVE_MODES.len(), 4, |rows, i, r| {
            let mut have = m.learned_mode_mask & (1 << i) != 0;
            if rows.tile_switch(r, OVERDRIVE_MODES[i], "Underlined modes can be chosen in the menu.", &mut have) {
                m.learned_mode_mask ^= 1 << i;
                changed = true;
            }
        });
    }
    rows.heading("At the moment", "");
    changed |= value!(rows, "HP now", "0 is knocked out.", m.hp, 0..=99_999);
    changed |= value!(rows, "MP now", "What is left.", m.mp, 0..=9999);
    if id < 8 {
        changed |= value!(rows, "AP", "All that was ever earned.", m.ap, 0..=999_999_999);
        changed |= value!(rows, "AP to next level", "Counted towards the next sphere level.", m.next_ap, 0..=999_999);
        changed |= value!(rows, "Sphere levels used", "Steps already taken on the Sphere Grid.", m.sphere_levels_used, 0..=255);
    }
    rows.heading("Base values", "before Sphere Grid and equipment. The game adds those when it loads.");
    changed |= value!(rows, "Base HP", "", m.base_hp, 0..=99_999);
    changed |= value!(rows, "Base MP", "", m.base_mp, 0..=9999);
    for (i, (name, _)) in STATS.iter().enumerate() {
        changed |= value!(rows, &say("Base: {}", &[&tr(name).to_lowercase()]), "", m.base_stats[i], 0..=255);
    }
    rows.heading("Records", "");
    changed |= value!(rows, "Battles", "", m.battles, 0..=999_999);
    changed |= value!(rows, "Enemies defeated", "", m.kills, 0..=999_999);
    changed |= value!(rows, "Times knocked out", "", m.knockouts, 0..=999_999);
    rows.heading("Party flags", "The story sets them. Wrong ones can block a scene.");
    for (bit, label) in [(4, "Has joined once"), (1, "Has left for good"), (2, "Cannot be swapped")] {
        let mut on = m.party_flags & (1 << bit) != 0;
        if rows.switch(label, "", &mut on, ON_OFF) {
            m.party_flags ^= 1 << bit;
            changed = true;
        }
    }
    if changed {
        save.set_party_member(&m);
    }
}

fn raw_items_window(rows: &mut Rows, save: &mut FfxSave) {
    rows.heading("Slot, item number and count", "8192 is the first item; 255 marks a free slot");
    rows.tiles(ITEM_SLOT_COUNT * 2, 2, |rows, i, r| {
        let mut it = save.item(i / 2);
        let changed = if i % 2 == 0 {
            let mut id = it.id as i64;
            let name = format!("{}   {}", i / 2 + 1, if it.count > 0 { item_name(it.id) } else { tr("free") });
            let c = rows.tile_number(r, &name, "The number of the item.", &mut id, Number::new(0..=0xFFFF));
            it.id = id as u16;
            c
        } else {
            let mut n = it.count as i64;
            let c = rows.tile_number(r, "Count", "More than 99 confuses the menus.", &mut n, Number::new(0..=255));
            it.count = n as u8;
            c
        };
        if changed {
            save.set_item(i / 2, it.id, it.count);
        }
    });
}

fn gear_window(rows: &mut Rows, save: &mut FfxSave, index: usize) -> Then {
    let mut then = Then::Nothing;
    let mut e = save.equipment(index);
    let mut changed = false;
    let owner = CHARACTER_NAMES.get(e.owner as usize).copied().unwrap_or("?");
    let kind = tr(if e.kind == 0 { "weapon" } else { "armour" });
    rows.info(e.title(), "The game chooses the name by the abilities.", &format!("{owner}, {kind}"));
    let worn = e.equipped_by != UNEQUIPPED;
    if worn {
        rows.info("Worn", "To take it off, put something else on.", owner);
    } else if rows.action("Put on", "In place of what its owner wears now.", owner) {
        save.equip(index);
        return Then::Say(say("{} wears {}.", &[&owner, &e.title()]));
    }
    changed |= value!(rows, "Slots", "How many abilities fit on it.", e.slots, 0..=4);
    for i in 0..4 {
        let name = ability_name(e.abilities[i]);
        if i < e.slots as usize || name.is_some() {
            let help = "Choose another ability.";
            if rows.action(&say("Ability {}", &[&(i + 1)]), help, name.unwrap_or("Free")) {
                then = Then::Open(Over::Ability(index, i));
            }
        }
    }
    rows.heading("Advanced", "");
    changed |= value!(rows, "Attack power", "16 for almost everything.", e.attack_power, 0..=255);
    changed |= value!(rows, "Critical bonus", "Per cent added to the chance of a critical hit.", e.crit_bonus, 0..=100);
    changed |= value!(rows, "Damage formula", "1 is the usual one.", e.damage_formula, 0..=255);
    for (bit, label, help) in [
        (0, "Cannot be sold", "Also not thrown away after a battle."),
        (2, "Celestial weapon", "The game treats it as one of the legendary weapons."),
        (3, "Cannot be customized", "No abilities can be added in the game."),
    ] {
        let mut on = e.flags & (1 << bit) != 0;
        if rows.switch(label, help, &mut on, ON_OFF) {
            e.flags ^= 1 << bit;
            changed = true;
        }
    }
    if changed {
        e.rename();
        save.set_equipment(&e);
        save.refresh();
    }
    if !worn {
        rows.space();
        if rows.action("Throw away", "Undo brings it back.", e.title()) {
            save.remove_equipment(index);
            return Then::Close;
        }
    }
    then
}

pub fn run_gui(initial_path: Option<PathBuf>) -> Result<()> {
    library::load_language();
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size([1280.0 * U + 160.0, 760.0])
            .with_min_inner_size([860.0, 560.0]),
        ..Default::default()
    };
    eframe::run_native(
        "FFX Save Editor",
        options,
        Box::new(move |cc| {
            look::setup(&cc.egui_ctx);
            Ok(Box::new(FfxSaveEditorApp::new(initial_path).with_pad(&cc.egui_ctx)))
        }),
    )
    .map_err(|e| anyhow::anyhow!("eframe error: {e}"))
}
