//! Desktop GUI for `ffx-save-editor` built with `eframe` / `egui` + `rfd`.

use crate::card_dir::{list_card_dir_saves, read_card_dir_save, write_card_dir_save};
use crate::cli::{detect_source_kind, SourceKind};
use crate::ffx_hd::{read_hd_or_raw_save, write_hd_save, write_raw_save};
use crate::mc_ps2::Ps2MemCard;
use crate::save::{
    format_play_time, item_name, FfxSave, SaveRegion, CHAPTER_PRESETS, CHARACTER_NAMES,
    EQUIPMENT_COUNT, ITEM_SLOT_COUNT, OVERDRIVE_MODES, PARTY_SLOT_COUNT, STAT_NAMES,
};
use anyhow::Result;
use eframe::egui;
use std::path::PathBuf;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Tab {
    Overview,
    Party,
    Items,
    Equipment,
    AlBhed,
    Convert,
}

#[derive(Debug, Clone)]
struct SlotEntry {
    label: String,
    region: SaveRegion,
    slot_index: u8,
    save: FfxSave,
}

pub struct FfxSaveEditorApp {
    source_path: Option<PathBuf>,
    source_kind: Option<SourceKind>,
    slots: Vec<SlotEntry>,
    selected_slot: usize,
    selected_char: usize,
    tab: Tab,
    dirty: bool,
    status: String,
    export_region: SaveRegion,
    export_slot: u8,
    item_filter: String,
}

impl FfxSaveEditorApp {
    pub fn new(initial_path: Option<PathBuf>) -> Self {
        let mut app = Self {
            source_path: None,
            source_kind: None,
            slots: Vec::new(),
            selected_slot: 0,
            selected_char: 0,
            tab: Tab::Overview,
            dirty: false,
            status: "Open a PCSX2 .ps2 memory card, ffx-pc card folder, or FFX HD PC save file."
                .into(),
            export_region: SaveRegion::Pal,
            export_slot: 0,
            item_filter: String::new(),
        };
        if let Some(p) = initial_path {
            if let Err(e) = app.load_path(p) {
                app.status = format!("Error: {e:#}");
            }
        }
        app
    }

    fn load_path(&mut self, path: PathBuf) -> Result<()> {
        let kind = detect_source_kind(&path);
        let mut loaded = Vec::new();
        match kind {
            SourceKind::Ps2Card => {
                let mc = Ps2MemCard::open(&path)?;
                for info in mc.list_ffx_saves()? {
                    let save = mc.read_ffx_save(&info.dir_name)?;
                    loaded.push(SlotEntry {
                        label: format!("Slot {:02} ({})", info.slot_index, info.dir_name),
                        region: info.region,
                        slot_index: info.slot_index,
                        save,
                    });
                }
            }
            SourceKind::CardDir => {
                for info in list_card_dir_saves(&path)? {
                    let save = read_card_dir_save(&path, &info.dir_name)?;
                    loaded.push(SlotEntry {
                        label: format!("Slot {:02} ({})", info.slot_index, info.dir_name),
                        region: info.region,
                        slot_index: info.slot_index,
                        save,
                    });
                }
            }
            SourceKind::File => {
                let save = read_hd_or_raw_save(&path)?;
                let slot_index = save.slot();
                let tag = if save.hd_trailer.is_empty() {
                    "Raw 0x64F8"
                } else {
                    "FFX HD PC"
                };
                loaded.push(SlotEntry {
                    label: format!("Slot {:02} ({})", slot_index, tag),
                    region: SaveRegion::Pal,
                    slot_index,
                    save,
                });
            }
        }

        self.source_path = Some(path.clone());
        self.source_kind = Some(kind);
        self.slots = loaded;
        self.selected_slot = 0;
        self.dirty = false;
        self.status = format!("Loaded {} ({} slot(s))", path.display(), self.slots.len());
        Ok(())
    }

    fn save_current(&mut self) -> Result<()> {
        let Some(path) = self.source_path.clone() else {
            return Ok(());
        };
        let Some(kind) = self.source_kind else {
            return Ok(());
        };
        let Some(entry) = self.slots.get_mut(self.selected_slot) else {
            return Ok(());
        };
        entry.save.sync_summary_and_checksum();
        match kind {
            SourceKind::Ps2Card => {
                let mut mc = Ps2MemCard::open(&path)?;
                mc.write_ffx_save(entry.region, entry.slot_index, &mut entry.save)?;
                mc.save(&path)?;
            }
            SourceKind::CardDir => {
                write_card_dir_save(&path, entry.region, entry.slot_index, &mut entry.save)?;
            }
            SourceKind::File => {
                if !entry.save.hd_trailer.is_empty() {
                    write_hd_save(&path, &mut entry.save)?;
                } else {
                    write_raw_save(&path, &mut entry.save)?;
                }
            }
        }
        self.dirty = false;
        self.status = format!(
            "Saved {} (CRC16=0x{:04X})",
            path.display(),
            entry.save.header_checksum()
        );
        Ok(())
    }

    fn current_save_mut(&mut self) -> Option<&mut FfxSave> {
        self.slots.get_mut(self.selected_slot).map(|e| &mut e.save)
    }
}

impl eframe::App for FfxSaveEditorApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        // Apply clean FFX-inspired dark visuals once
        let mut visuals = egui::Visuals::dark();
        visuals.panel_fill = egui::Color32::from_rgb(14, 22, 36);
        visuals.window_fill = egui::Color32::from_rgb(18, 28, 46);
        ctx.set_visuals(visuals);

        egui::TopBottomPanel::top("top_bar").show(ctx, |ui| {
            ui.horizontal(|ui| {
                ui.heading("Final Fantasy X Save Editor");
                ui.separator();
                if ui.button("Open File (.ps2 / FFX HD)").clicked() {
                    if let Some(p) = rfd::FileDialog::new()
                        .add_filter("FFX Saves & PS2 Cards", &["ps2", "mcd"])
                        .pick_file()
                    {
                        if let Err(e) = self.load_path(p) {
                            self.status = format!("Error: {e:#}");
                        }
                    }
                }
                if ui.button("Open ffx-pc Card Folder").clicked() {
                    if let Some(p) = rfd::FileDialog::new().pick_folder() {
                        if let Err(e) = self.load_path(p) {
                            self.status = format!("Error: {e:#}");
                        }
                    }
                }
                ui.add_enabled_ui(!self.slots.is_empty(), |ui| {
                    let save_label = if self.dirty { "Save *" } else { "Save" };
                    if ui.button(save_label).clicked() {
                        if let Err(e) = self.save_current() {
                            self.status = format!("Save failed: {e:#}");
                        }
                    }
                });
            });
        });

        egui::TopBottomPanel::bottom("status_bar").show(ctx, |ui| {
            ui.horizontal(|ui| {
                ui.label(&self.status);
            });
        });

        egui::SidePanel::left("slots_panel")
            .resizable(true)
            .default_width(230.0)
            .show(ctx, |ui| {
                ui.heading("Save Slots");
                ui.separator();
                if self.slots.is_empty() {
                    ui.label("No save loaded.");
                } else {
                    egui::ScrollArea::vertical().show(ui, |ui| {
                        for (idx, entry) in self.slots.iter().enumerate() {
                            let selected = idx == self.selected_slot;
                            let crc_tag = if entry.save.checksum_valid() {
                                "CRC OK"
                            } else {
                                "CRC BAD"
                            };
                            let text = format!(
                                "{}\n{} | {} Gil | {}",
                                entry.label,
                                format_play_time(entry.save.play_seconds()),
                                entry.save.gil(),
                                crc_tag
                            );
                            if ui.selectable_label(selected, text).clicked() {
                                self.selected_slot = idx;
                            }
                        }
                    });
                }
                ui.separator();
                ui.heading("Quick Actions");
                ui.add_enabled_ui(!self.slots.is_empty(), |ui| {
                    if ui.button("Heal All HP/MP").clicked() {
                        if let Some(s) = self.current_save_mut() {
                            s.heal_all();
                            s.sync_summary_and_checksum();
                            self.dirty = true;
                        }
                    }
                    if ui.button("Max Party & 99M Gil").clicked() {
                        if let Some(s) = self.current_save_mut() {
                            s.max_party();
                            s.sync_summary_and_checksum();
                            self.dirty = true;
                        }
                    }
                    if ui.button("Unlock All 26 Al Bhed").clicked() {
                        if let Some(s) = self.current_save_mut() {
                            s.unlock_all_al_bhed();
                            s.sync_summary_and_checksum();
                            self.dirty = true;
                        }
                    }
                    if ui.button("Fill Common Items x99").clicked() {
                        if let Some(s) = self.current_save_mut() {
                            s.fill_common_items();
                            s.sync_summary_and_checksum();
                            self.dirty = true;
                        }
                    }
                });
            });

        egui::CentralPanel::default().show(ctx, |ui| {
            if self.slots.is_empty() {
                ui.centered_and_justified(|ui| {
                    ui.label("Open a PCSX2 .ps2 memory card, ffx-pc card folder, or FFX HD PC save to begin.");
                });
                return;
            }

            ui.horizontal(|ui| {
                ui.selectable_value(&mut self.tab, Tab::Overview, "Overview & Warp");
                ui.selectable_value(&mut self.tab, Tab::Party, "Party & Aeons");
                ui.selectable_value(&mut self.tab, Tab::Items, "Items");
                ui.selectable_value(&mut self.tab, Tab::Equipment, "Equipment");
                ui.selectable_value(&mut self.tab, Tab::AlBhed, "Al Bhed & Options");
                ui.selectable_value(&mut self.tab, Tab::Convert, "Convert / Export");
            });
            ui.separator();

            match self.tab {
                Tab::Overview => self.draw_overview_tab(ui),
                Tab::Party => self.draw_party_tab(ui),
                Tab::Items => self.draw_items_tab(ui),
                Tab::Equipment => self.draw_equipment_tab(ui),
                Tab::AlBhed => self.draw_albhed_tab(ui),
                Tab::Convert => self.draw_convert_tab(ui),
            }
        });
    }
}

impl FfxSaveEditorApp {
    fn draw_overview_tab(&mut self, ui: &mut egui::Ui) {
        let mut changed = false;
        let Some(save) = self.current_save_mut() else {
            return;
        };

        egui::Grid::new("overview_grid").num_columns(2).striped(true).show(ui, |ui| {
            ui.label("Save Language:");
            let mut is_en = save.is_english_encoding();
            ui.horizontal(|ui| {
                if ui.selectable_value(&mut is_en, true, "English / Western").changed()
                    || ui.selectable_value(&mut is_en, false, "Japanese (JP)").changed()
                {
                    save.set_english_encoding(is_en);
                    changed = true;
                }
            });
            ui.end_row();

            ui.label("Tidus Name:");
            if save.is_english_encoding() {
                let mut name = save.tidus_name();
                if ui.text_edit_singleline(&mut name).changed() {
                    save.set_tidus_name(&name);
                    changed = true;
                }
            } else {
                ui.label("(JP-encoded raw bytes preserved verbatim)");
            }
            ui.end_row();

            ui.label("Gil:");
            let mut gil = save.gil();
            if ui.add(egui::DragValue::new(&mut gil).range(0..=999_999_999)).changed() {
                save.set_gil(gil);
                changed = true;
            }
            ui.end_row();

            ui.label("Play Time (seconds):");
            let mut secs = save.play_seconds();
            ui.horizontal(|ui| {
                if ui.add(egui::DragValue::new(&mut secs).range(0..=35_999_999)).changed() {
                    save.set_play_seconds(secs);
                    changed = true;
                }
                ui.label(format!("({})", format_play_time(secs)));
            });
            ui.end_row();

            ui.label("Battle Count:");
            let mut battles = save.battle_count();
            if ui.add(egui::DragValue::new(&mut battles).range(0..=999_999)).changed() {
                save.set_battle_count(battles);
                changed = true;
            }
            ui.end_row();

            ui.label("Story Progress:");
            let mut story = save.story_progress();
            if ui.add(egui::DragValue::new(&mut story).range(0..=4000)).changed() {
                save.set_story_progress(story);
                changed = true;
            }
            ui.end_row();

            let mut loc = save.location();
            ui.label("Location (Event / Map / Area / Entry):");
            ui.horizontal(|ui| {
                let mut lchg = false;
                lchg |= ui.add(egui::DragValue::new(&mut loc.event_id).prefix("Ev:")).changed();
                lchg |= ui.add(egui::DragValue::new(&mut loc.map).prefix("Map:")).changed();
                lchg |= ui.add(egui::DragValue::new(&mut loc.area).prefix("Area:")).changed();
                lchg |= ui.add(egui::DragValue::new(&mut loc.entry).prefix("Ent:")).changed();
                if lchg {
                    save.set_location(&loc);
                    changed = true;
                }
            });
            ui.end_row();

            ui.label("CRC-16 Checksum:");
            let valid = save.checksum_valid();
            ui.colored_label(
                if valid { egui::Color32::LIGHT_GREEN } else { egui::Color32::LIGHT_RED },
                format!(
                    "Header 0x{:04X} | Body 0x{:04X} | Computed 0x{:04X} ({})",
                    save.header_checksum(),
                    save.body_checksum(),
                    save.compute_crc16(),
                    if valid { "VALID" } else { "NEEDS SAVE" }
                ),
            );
            ui.end_row();
        });

        ui.separator();
        ui.heading("Chapter Warp Presets");
        egui::ScrollArea::vertical().max_height(260.0).show(ui, |ui| {
            ui.horizontal_wrapped(|ui| {
                for preset in CHAPTER_PRESETS {
                    if ui
                        .button(preset.label)
                        .on_hover_text(format!(
                            "event={} map={} area={} story={:?}",
                            preset.event_id, preset.map_id, preset.area_id, preset.story_progress
                        ))
                        .clicked()
                    {
                        save.apply_warp_preset(preset);
                        changed = true;
                    }
                }
            });
        });

        if changed {
            save.sync_summary_and_checksum();
            self.dirty = true;
        }
    }

    fn draw_party_tab(&mut self, ui: &mut egui::Ui) {
        let mut changed = false;
        let selected_char = self.selected_char;
        ui.horizontal_wrapped(|ui| {
            for (id, &name) in CHARACTER_NAMES.iter().enumerate() {
                if ui.selectable_label(self.selected_char == id, name).clicked() {
                    self.selected_char = id;
                }
            }
        });
        ui.separator();

        let Some(save) = self.current_save_mut() else {
            return;
        };
        if selected_char >= PARTY_SLOT_COUNT {
            return;
        }
        let mut m = save.party_member(selected_char);
        egui::Grid::new("party_grid").num_columns(4).striped(true).show(ui, |ui| {
            ui.label("HP / Max HP:");
            changed |= ui.add(egui::DragValue::new(&mut m.hp).range(0..=99999)).changed();
            changed |= ui.add(egui::DragValue::new(&mut m.max_hp).range(0..=99999)).changed();
            ui.label(format!("Base: {}", m.base_hp));
            ui.end_row();

            ui.label("MP / Max MP:");
            changed |= ui.add(egui::DragValue::new(&mut m.mp).range(0..=9999)).changed();
            changed |= ui.add(egui::DragValue::new(&mut m.max_mp).range(0..=9999)).changed();
            ui.label(format!("Base: {}", m.base_mp));
            ui.end_row();

            ui.label("Sphere Levels / AP:");
            changed |= ui.add(egui::DragValue::new(&mut m.sphere_levels).range(0..=99).prefix("S.Lv:")).changed();
            changed |= ui.add(egui::DragValue::new(&mut m.ap).range(0..=999_999_999).prefix("AP:")).changed();
            ui.label(format!("Used: {}", m.sphere_levels_used));
            ui.end_row();

            ui.label("Overdrive:");
            changed |= ui.add(egui::DragValue::new(&mut m.overdrive).range(0..=255)).changed();
            changed |= ui.add(egui::DragValue::new(&mut m.overdrive_max).range(0..=255).prefix("Max:")).changed();
            let mode_name = OVERDRIVE_MODES
                .get(m.overdrive_mode as usize)
                .copied()
                .unwrap_or("Mode");
            ui.label(format!("Mode: {} ({})", mode_name, m.overdrive_mode));
            ui.end_row();

            for (i, &sname) in STAT_NAMES.iter().enumerate() {
                ui.label(sname);
                changed |= ui.add(egui::DragValue::new(&mut m.stats[i]).range(0..=255)).changed();
                ui.label("Base:");
                changed |= ui.add(egui::DragValue::new(&mut m.base_stats[i]).range(0..=255)).changed();
                ui.end_row();
            }

            ui.label("Party Flags:");
            let mut in_party = (m.party_flags & 1) != 0;
            let mut joined = (m.party_flags & 0x10) != 0;
            if ui.checkbox(&mut in_party, "In Party").changed() {
                if in_party { m.party_flags |= 1; } else { m.party_flags &= !1; }
                changed = true;
            }
            if ui.checkbox(&mut joined, "Has Joined").changed() {
                if joined { m.party_flags |= 0x10; } else { m.party_flags &= !0x10; }
                changed = true;
            }
            ui.label(format!("0x{:02X}", m.party_flags));
            ui.end_row();
        });

        if changed {
            save.set_party_member(&m);
            save.sync_summary_and_checksum();
            self.dirty = true;
        }
    }

    fn draw_items_tab(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.label("Filter:");
            ui.text_edit_singleline(&mut self.item_filter);
        });
        let filter = self.item_filter.to_ascii_lowercase();
        let mut changed = false;
        let Some(save) = self.current_save_mut() else {
            return;
        };
        egui::ScrollArea::vertical().show(ui, |ui| {
            egui::Grid::new("items_grid").num_columns(4).striped(true).show(ui, |ui| {
                ui.strong("Slot");
                ui.strong("Item ID");
                ui.strong("Name");
                ui.strong("Qty");
                ui.end_row();
                for slot in 0..ITEM_SLOT_COUNT {
                    let mut it = save.item(slot);
                    let name = item_name(it.id);
                    if !filter.is_empty() && !name.to_ascii_lowercase().contains(&filter) {
                        continue;
                    }
                    if filter.is_empty() && slot >= 64 && (it.id == 0 || it.id == 0x00FF) && it.count == 0 {
                        continue;
                    }
                    ui.label(format!("#{:03}", slot));
                    let mut item_chg = false;
                    item_chg |= ui.add(egui::DragValue::new(&mut it.id).hexadecimal(4, false, true)).changed();
                    ui.label(name);
                    item_chg |= ui.add(egui::DragValue::new(&mut it.count).range(0..=99)).changed();
                    if item_chg {
                        save.set_item(slot, it.id, it.count);
                        changed = true;
                    }
                    ui.end_row();
                }
            });
        });
        if changed {
            save.sync_summary_and_checksum();
            self.dirty = true;
        }
    }

    fn draw_equipment_tab(&mut self, ui: &mut egui::Ui) {
        let mut changed = false;
        let Some(save) = self.current_save_mut() else {
            return;
        };
        egui::ScrollArea::vertical().show(ui, |ui| {
            egui::Grid::new("equip_grid").num_columns(7).striped(true).show(ui, |ui| {
                ui.strong("#");
                ui.strong("Owner");
                ui.strong("Kind");
                ui.strong("Slots");
                ui.strong("Atk");
                ui.strong("Crit");
                ui.strong("Abilities (hex)");
                ui.end_row();
                for idx in 0..EQUIPMENT_COUNT {
                    let mut eq = save.equipment(idx);
                    if eq.occupied == 0 {
                        continue;
                    }
                    ui.label(format!("{:03}", idx));
                    ui.label(CHARACTER_NAMES.get(eq.owner as usize).copied().unwrap_or("?"));
                    ui.label(if eq.kind == 0 { "Weapon" } else { "Armor" });
                    let mut echg = false;
                    echg |= ui.add(egui::DragValue::new(&mut eq.slots).range(0..=4)).changed();
                    echg |= ui.add(egui::DragValue::new(&mut eq.attack_power).range(0..=255)).changed();
                    echg |= ui.add(egui::DragValue::new(&mut eq.crit_bonus).range(0..=100)).changed();
                    ui.label(format!(
                        "{:04X} {:04X} {:04X} {:04X}",
                        eq.abilities[0], eq.abilities[1], eq.abilities[2], eq.abilities[3]
                    ));
                    if echg {
                        save.set_equipment(&eq);
                        changed = true;
                    }
                    ui.end_row();
                }
            });
        });
        if changed {
            save.sync_summary_and_checksum();
            self.dirty = true;
        }
    }

    fn draw_albhed_tab(&mut self, ui: &mut egui::Ui) {
        let mut changed = false;
        let Some(save) = self.current_save_mut() else {
            return;
        };
        let mut mask = save.al_bhed_flags();
        ui.heading(format!("Al Bhed Primers ({}/26)", mask.count_ones()));
        ui.horizontal_wrapped(|ui| {
            for i in 0..26u32 {
                let letter = (b'A' + i as u8) as char;
                let mut known = (mask & (1 << i)) != 0;
                if ui.checkbox(&mut known, format!("Vol. {:02} ({})", i + 1, letter)).changed() {
                    if known { mask |= 1 << i; } else { mask &= !(1 << i); }
                    changed = true;
                }
            }
        });
        if changed {
            save.set_al_bhed_flags(mask);
            save.sync_summary_and_checksum();
            self.dirty = true;
        }
    }

    fn draw_convert_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("Cross-Format Conversion");
        ui.label("Export the currently selected slot to PCSX2 (.ps2), ffx-pc card folder, or FFX HD Remaster PC (ffx_001).");
        ui.horizontal(|ui| {
            ui.label("Target Region:");
            for (r, name) in [
                (SaveRegion::Pal, "PAL (SCES-50490)"),
                (SaveRegion::Usa, "USA (SLUS-20312)"),
                (SaveRegion::JpIntl, "JP-Intl (SLPS-25088)"),
                (SaveRegion::Jp, "JP (SLPS-25050)"),
                (SaveRegion::KoreaIntl, "Korea-Intl (SLPM-67513)"),
            ] {
                ui.selectable_value(&mut self.export_region, r, name);
            }
        });
        ui.horizontal(|ui| {
            ui.label("Target Slot (0..98):");
            ui.add(egui::DragValue::new(&mut self.export_slot).range(0..=98));
        });
        ui.separator();

        let region = self.export_region;
        let slot = self.export_slot;
        ui.horizontal(|ui| {
            if ui.button("Export to ffx-pc Card Folder...").clicked() {
                if let Some(dir) = rfd::FileDialog::new().pick_folder() {
                    if let Some(s) = self.current_save_mut() {
                        let mut copy = s.clone();
                        match write_card_dir_save(&dir, region, slot, &mut copy) {
                            Ok(p) => self.status = format!("Exported ffx-pc save: {}", p.display()),
                            Err(e) => self.status = format!("Export error: {e:#}"),
                        }
                    }
                }
            }
            if ui.button("Inject into PCSX2 .ps2 Card...").clicked() {
                if let Some(ps2_path) = rfd::FileDialog::new()
                    .add_filter("PCSX2 Memory Card", &["ps2", "mcd"])
                    .pick_file()
                {
                    if let Some(s) = self.current_save_mut() {
                        let mut copy = s.clone();
                        match Ps2MemCard::open(&ps2_path).and_then(|mut mc| {
                            let d = mc.write_ffx_save(region, slot, &mut copy)?;
                            mc.save(&ps2_path)?;
                            Ok(d)
                        }) {
                            Ok(d) => self.status = format!("Injected {} into {}", d, ps2_path.display()),
                            Err(e) => self.status = format!("Inject error: {e:#}"),
                        }
                    }
                }
            }
            if ui.button("Export to FFX HD Remaster PC...").clicked() {
                if let Some(hd_path) = rfd::FileDialog::new()
                    .set_file_name(format!("ffx_{:03}", slot + 1))
                    .save_file()
                {
                    if let Some(s) = self.current_save_mut() {
                        let mut copy = s.clone();
                        match write_hd_save(&hd_path, &mut copy) {
                            Ok(()) => self.status = format!("Exported FFX HD PC save: {}", hd_path.display()),
                            Err(e) => self.status = format!("Export error: {e:#}"),
                        }
                    }
                }
            }
        });
    }
}

pub fn run_gui(initial_path: Option<PathBuf>) -> Result<()> {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size([1080.0, 720.0])
            .with_min_inner_size([820.0, 520.0]),
        ..Default::default()
    };
    eframe::run_native(
        "FFX Save Editor",
        options,
        Box::new(move |_cc| Ok(Box::new(FfxSaveEditorApp::new(initial_path)))),
    )
    .map_err(|e| anyhow::anyhow!("eframe error: {e}"))
}
