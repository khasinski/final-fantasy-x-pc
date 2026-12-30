//! The look of the port's Escape menu (port/sdl/menu_paint.c) and its rows as widgets: brush strokes, black fields,
//! an orange stroke under what is chosen, and the game's cursor. Rows work with the mouse and the arrow keys.

use crate::library::thousands;
use crate::words::tr;
use eframe::egui::{self, epaint, pos2, vec2, Align2, Color32, FontId, Pos2, Rect, Sense, Ui, Vec2};
use std::ops::RangeInclusive;

/// Points per unit of the menu, whose screen is 1280 x 960.
pub const U: f32 = 0.66;
pub const ROW: f32 = 38.0;
pub const STEP: f32 = 45.0;
pub const TEXT: f32 = 18.5;

const fn rgb(r: f32, g: f32, b: f32) -> Color32 {
    Color32::from_rgb((r * 255.0) as u8, (g * 255.0) as u8, (b * 255.0) as u8)
}

pub const WHITE: Color32 = rgb(0.96, 0.96, 0.96);
pub const GREY: Color32 = rgb(0.70, 0.71, 0.74);
pub const BLACK: Color32 = rgb(0.06, 0.06, 0.07);
pub const NAVY: Color32 = rgb(0.16, 0.16, 0.36);
pub const GOLD: Color32 = rgb(0.98, 0.76, 0.15);
pub const BAND: Color32 = rgb(0.97, 0.75, 0.28);
pub const TEAL: Color32 = rgb(0.35, 0.85, 0.72);
pub const WARN: Color32 = rgb(1.0, 0.66, 0.58);

pub fn setup(ctx: &egui::Context) {
    let mut fonts = egui::FontDefinitions::default();
    let plex = include_bytes!(concat!(env!("OUT_DIR"), "/plex.ttf"));
    fonts.font_data.insert("plex".into(), std::sync::Arc::new(egui::FontData::from_static(plex)));
    fonts.families.get_mut(&egui::FontFamily::Proportional).unwrap().insert(0, "plex".into());
    ctx.set_fonts(fonts);

    ctx.set_theme(egui::Theme::Dark);
    ctx.style_mut(|s| {
        let v = &mut s.visuals;
        v.panel_fill = NAVY;
        v.override_text_color = Some(WHITE);
        v.extreme_bg_color = rgb(0.10, 0.11, 0.22);
        v.selection.bg_fill = rgb(0.76, 0.36, 0.05);
        v.selection.stroke.color = WHITE;
        v.text_cursor.stroke.color = GOLD;
        s.animation_time = 0.0; // windows and scroll bars are there at once, as in the game
        s.spacing.item_spacing = Vec2::ZERO;
        s.spacing.scroll = egui::style::ScrollStyle::solid();
        s.spacing.scroll.bar_width = 14.0;
        s.spacing.scroll.handle_min_length = 40.0;
        s.spacing.scroll.foreground_color = false;
        s.override_font_id = Some(FontId::proportional(TEXT));
        for w in [&mut v.widgets.inactive, &mut v.widgets.hovered, &mut v.widgets.active] {
            w.bg_fill = GOLD;
            w.weak_bg_fill = Color32::TRANSPARENT;
            w.bg_stroke = egui::Stroke::NONE;
            w.expansion = 0.0;
            w.corner_radius = egui::CornerRadius::ZERO;
        }
    });
}

/* ---- strokes ---- */

fn noise(n: i32) -> f32 {
    let u = n as u32;
    let u = (u << 13) ^ u;
    let v = u.wrapping_mul(u.wrapping_mul(u).wrapping_mul(15731).wrapping_add(789_221)).wrapping_add(1_376_312_589);
    1.0 - (v & 0x7FFF_FFFF) as f32 / 1_073_741_824.0
}

fn rag(y: f32, seed: i32) -> f32 {
    let i = y.floor();
    let f = y - i;
    let at = i as i32 + seed * 977;
    noise(at) * (1.0 - f) + noise(at + 1) * f
}

fn mix(a: Color32, b: Color32, t: f32) -> Color32 {
    let c = |x: u8, y: u8| (x as f32 + (y as f32 - x as f32) * t.clamp(0.0, 1.0)) as u8;
    Color32::from_rgb(c(a.r(), b.r()), c(a.g(), b.g()), c(a.b(), b.b()))
}

/// A band whose colour runs from `a` to `b`, with frayed ends of the given lengths (in units of the menu).
pub fn stroke(p: &egui::Painter, r: Rect, a: Color32, b: Color32, torn_left: f32, torn_right: f32, seed: i32) {
    if !p.clip_rect().intersects(r.expand(60.0)) {
        return;
    }
    let px = 1.0 / p.ctx().pixels_per_point();
    let mut mesh = epaint::Mesh::default();
    let mut quad = |x0: f32, x1: f32, y: f32, cover: f32| {
        if x1 <= x0 {
            return;
        }
        let i = mesh.vertices.len() as u32;
        let color = |x: f32| mix(a, b, (x - r.left()) / r.width()).gamma_multiply(cover);
        mesh.colored_vertex(pos2(x0, y), color(x0));
        mesh.colored_vertex(pos2(x1, y), color(x1));
        mesh.colored_vertex(pos2(x1, y + px), color(x1));
        mesh.colored_vertex(pos2(x0, y + px), color(x0));
        mesh.add_triangle(i, i + 1, i + 2);
        mesh.add_triangle(i, i + 2, i + 3);
    };
    for j in 0..(r.height() / px).round() as i32 {
        let y = r.top() + j as f32 * px;
        let line = j as f32 * px / U;
        let ragged = 0.65 * rag(line / 3.0, seed) + 0.35 * rag(line / 7.0, seed + 5);
        let mut left = r.left();
        let mut right = r.right();
        if torn_left > 0.0 {
            left += (torn_left * 0.2 + ragged * torn_left * 0.6) * U;
            if rag(line / 1.6, seed + 19) > 0.2 {
                quad(left - torn_left * 0.7 * U, left, y, 0.75);
            }
        }
        if torn_right > 0.0 {
            right += (-torn_right * 0.6 + ragged * torn_right * 0.8) * U;
            if rag(line / 1.6, seed + 9) > 0.15 {
                quad(right, right + torn_right * 0.7 * U, y, 0.75);
            }
        }
        quad(left, right, y, 1.0);
    }
    p.add(mesh);
}

pub fn underline(p: &egui::Painter, x: f32, y: f32, w: f32, seed: i32) {
    let r = Rect::from_min_size(pos2(x, y), vec2(w, 14.0 * U));
    stroke(p, r, rgb(0.80, 0.38, 0.05), rgb(0.72, 0.33, 0.04), 6.0, 14.0, seed);
}

pub fn background(p: &egui::Painter, r: Rect) {
    let (a, b) = (rgb(0.41, 0.65, 0.78), rgb(0.72, 0.74, 0.55));
    let mut mesh = epaint::Mesh::default();
    mesh.colored_vertex(r.left_top(), a);
    mesh.colored_vertex(r.right_top(), b);
    mesh.colored_vertex(r.right_bottom(), b);
    mesh.colored_vertex(r.left_bottom(), a);
    mesh.add_triangle(0, 1, 2);
    mesh.add_triangle(0, 2, 3);
    p.add(mesh);
}

fn triangle(p: &egui::Painter, at: Pos2, size: f32, direction: f32, color: Color32) {
    let points = vec![at + vec2(0.0, -size), at + vec2(direction * size * 1.75, 0.0), at + vec2(0.0, size)];
    p.add(egui::Shape::convex_polygon(points, color, egui::Stroke::NONE));
}

pub fn cursor(p: &egui::Painter, at: Pos2) {
    p.circle_filled(at, 21.0 * U, rgb(0.98, 0.72, 0.12).gamma_multiply(0.55));
    p.circle_filled(at, 19.0 * U, rgb(0.98, 0.76, 0.12));
    p.circle_filled(at, 13.0 * U, rgb(0.55, 0.55, 0.62));
    triangle(p, at - vec2(13.0 * U, 0.0), 17.0 * U, 1.0, rgb(0.08, 0.07, 0.10));
    triangle(p, at - vec2(10.0 * U, 0.0), 12.0 * U, 1.0, rgb(0.93, 0.93, 0.95));
}

/// Text with the hard shadow of the game, cut short if it is wider than `most`. Returns its width.
pub fn text(p: &egui::Painter, at: Pos2, align: Align2, size: f32, s: &str, color: Color32, most: f32) -> f32 {
    let mut job = egui::text::LayoutJob::simple_singleline(tr(s).into(), FontId::proportional(size), Color32::PLACEHOLDER);
    job.wrap = egui::text::TextWrapping::truncate_at_width(most.max(10.0));
    let galley = p.layout_job(job);
    let r = align.anchor_size(at, galley.size());
    p.galley_with_override_text_color(r.min + vec2(0.09, 0.09) * size, galley.clone(), Color32::from_black_alpha(215));
    p.galley_with_override_text_color(r.min, galley.clone(), color);
    p.galley_with_override_text_color(r.min + vec2(0.03 * size, 0.0), galley.clone(), color);
    galley.size().x
}

pub fn text_width(p: &egui::Painter, size: f32, s: &str) -> f32 {
    p.layout_no_wrap(tr(s).into(), FontId::proportional(size), WHITE).size().x
}

/* ---- keys ---- */

/// The row the cursor is on and the keys of this frame. Each page and each window over it has its own.
#[derive(Default)]
pub struct Nav {
    pub at: usize,
    count: usize,
    next: usize,
    pub keys: Keys,
    pub scroll: bool,
    pub help: String,
}

#[derive(Default, Clone, Copy)]
pub struct Keys {
    pub up: bool,
    pub down: bool,
    pub side: i64,
    pub enter: bool,
    /// Pages to go on (1) or back (-1)
    pub page: i64,
    pub escape: bool,
}

impl Keys {
    /// Takes the keys that move the cursor out of the input, before egui moves its own focus with them. While
    /// something is typed only the keys that lead out of the field count: they end it and go to the next row.
    pub fn take(ctx: &egui::Context, raw: &mut egui::RawInput) -> Self {
        use egui::{Event, Key};
        let mut keys = Self::default();
        let editing = ctx.memory(|m| m.focused()).filter(|_| ctx.wants_keyboard_input());
        raw.events.retain(|e| {
            let Event::Key { key, pressed, modifiers, .. } = e else {
                return true;
            };
            let count = if modifiers.shift { 10 } else { 1 };
            if modifiers.command || modifiers.alt {
                return true;
            }
            if editing.is_some() {
                match key {
                    Key::Tab if modifiers.shift => keys.up |= pressed,
                    Key::Tab | Key::ArrowDown => keys.down |= pressed,
                    Key::ArrowUp => keys.up |= pressed,
                    _ => return true,
                }
                return false;
            }
            match key {
                Key::Tab if *pressed => keys.page += if modifiers.shift { -1 } else { 1 },
                Key::ArrowUp => keys.up |= pressed,
                Key::ArrowDown => keys.down |= pressed,
                Key::ArrowLeft if *pressed => keys.side -= count,
                Key::ArrowRight if *pressed => keys.side += count,
                Key::Enter => keys.enter |= pressed,
                Key::Escape => keys.escape |= pressed,
                Key::Tab | Key::ArrowLeft | Key::ArrowRight => {}
                _ => return true,
            }
            false
        });
        keys.leave_field(ctx, editing);
        keys
    }

    /// Both together
    pub fn with(mut self, other: Keys) -> Keys {
        self.up |= other.up;
        self.down |= other.down;
        self.side += other.side;
        self.enter |= other.enter;
        self.page += other.page;
        self.escape |= other.escape;
        self
    }

    fn leave_field(&self, ctx: &egui::Context, editing: Option<egui::Id>) {
        let keys = self;
        if let Some(id) = editing.filter(|_| keys.up || keys.down) {
            ctx.memory_mut(|m| m.surrender_focus(id));
        }
    }
}

impl Nav {
    pub fn begin(&mut self, keys: Keys) {
        self.count = self.next;
        self.next = 0;
        self.keys = keys;
        self.scroll = keys.up || keys.down;
        if self.count > 0 {
            if keys.down {
                self.at = (self.at + 1) % self.count;
            } else if keys.up {
                self.at = (self.at + self.count - 1) % self.count;
            }
            self.at = self.at.min(self.count - 1);
        }
    }
}

struct Place {
    rect: Rect,
    selected: bool,
    response: egui::Response,
}

impl Place {
    /// Clicked, or Enter pressed on it
    fn activated(&self, nav: &Nav) -> bool {
        self.response.clicked() || self.selected && nav.keys.enter
    }
}

/// Lays rows out from top to bottom.
pub struct Rows<'a> {
    pub ui: &'a mut Ui,
    pub nav: &'a mut Nav,
}

/// How a number is changed: limits, what MAX sets, and how it is written.
pub struct Number {
    pub range: RangeInclusive<i64>,
    pub max: Option<i64>,
    pub unit: &'static str,
}

impl Number {
    pub fn new(range: RangeInclusive<i64>) -> Self {
        Self { range, max: None, unit: "" }
    }
    pub fn max(mut self, max: i64) -> Self {
        self.max = Some(max);
        self
    }
    pub fn unit(mut self, unit: &'static str) -> Self {
        self.unit = unit;
        self
    }
}

impl Rows<'_> {
    fn place(&mut self, size: Vec2, help: &str) -> Place {
        let (rect, response) = self.ui.allocate_exact_size(size, Sense::click());
        self.register(rect, response, help)
    }

    fn register(&mut self, rect: Rect, response: egui::Response, help: &str) -> Place {
        let index = self.nav.next;
        self.nav.next += 1;
        // The mouse moves the cursor only when it moves itself, so that it does not fight with the keys.
        let moving = self.ui.input(|i| i.pointer.delta() != Vec2::ZERO || i.pointer.any_pressed());
        if moving && self.ui.rect_contains_pointer(rect) {
            self.nav.at = index;
        }
        let selected = index == self.nav.at;
        if selected {
            self.nav.help = help.to_owned();
            if self.nav.scroll {
                self.ui.scroll_to_rect(rect.expand(STEP * 0.6), None);
            }
        }
        Place { rect, selected, response }
    }

    /// The purple stroke with the label. Returns where the black field for the value goes.
    fn labelled(&mut self, label: &str, help: &str) -> (Place, Rect) {
        let width = self.ui.available_width();
        let place = self.place(vec2(width, STEP), help);
        let row = Rect::from_min_size(place.rect.min, vec2(width, ROW));
        let end = (width * 0.33).clamp(230.0, 330.0);
        let seed = self.nav.next as i32;
        let p = self.ui.painter();
        let lab = Rect::from_min_size(row.min, vec2(end, ROW));
        let shade = Rect::from_min_size(pos2(row.left(), row.bottom() - 1.0), vec2(end - 7.0, 3.5));
        stroke(p, shade, rgb(0.18, 0.28, 0.33), rgb(0.22, 0.30, 0.33), 0.0, 40.0, 40 + seed);
        stroke(p, lab, rgb(0.44, 0.42, 0.66), rgb(0.30, 0.20, 0.38), 0.0, 60.0, 20 + seed);
        let value = Rect::from_min_max(pos2(row.left() + end + 34.0, row.top() + 2.0), row.max - vec2(12.0, 1.0));
        stroke(p, value, BLACK, BLACK, 18.0, 0.0, 60 + seed);
        text(p, pos2(row.left() + 58.0, row.center().y), Align2::LEFT_CENTER, TEXT, label, WHITE, end - 74.0);
        if place.selected {
            cursor(p, pos2(row.left() + 32.0, row.center().y));
        }
        (place, value)
    }

    fn arrow(&self, id: egui::Id, at: Pos2, direction: f32, selected: bool) -> i64 {
        let hit = Rect::from_center_size(at, vec2(38.0, ROW));
        let r = self.ui.interact(hit, id, Sense::click_and_drag());
        let color = if r.hovered() || selected { GOLD } else { GREY };
        let grow = if r.hovered() { 7.5 } else { 6.0 };
        triangle(self.ui.painter(), at - vec2(direction * 5.0, 0.0), grow, direction, color);
        // Held down, it goes on by itself, faster and faster.
        let mut steps = 0;
        if r.is_pointer_button_down_on() {
            let held = self.ui.input(|i| i.pointer.press_start_time().map_or(0.0, |t| i.time - t));
            let done: i64 = self.ui.data(|d| d.get_temp(id).unwrap_or(0));
            let due = if held < 0.4 { 1 } else { 1 + ((held - 0.4) * 12.0 + ((held - 0.4) * 4.0).powi(3)) as i64 };
            steps = due - done;
            self.ui.data_mut(|d| d.insert_temp(id, due));
            self.ui.ctx().request_repaint();
        } else {
            self.ui.data_mut(|d| d.remove::<i64>(id));
        }
        let big = if self.ui.input(|i| i.modifiers.shift) { 10 } else { 1 };
        steps * big * direction as i64
    }

    /// A number between two arrows. It can be typed, dragged, stepped, or set to its maximum.
    fn stepper(&mut self, id: egui::Id, r: Rect, v: &mut i64, n: &Number, selected: bool, spread: f32) -> bool {
        let before = *v;
        let c = r.center();
        let mut by = self.arrow(id.with("less"), c - vec2(spread, 0.0), -1.0, selected);
        by += self.arrow(id.with("more"), c + vec2(spread, 0.0), 1.0, selected);
        if selected {
            by += self.nav.keys.side;
        }
        if by != 0 {
            *v = (*v + by).clamp(*n.range.start(), *n.range.end());
        }
        let field = Rect::from_center_size(c, vec2(spread * 2.0 - 40.0, r.height()));
        let unit = n.unit;
        let speed = ((n.range.end() - n.range.start()) as f64 / 600.0).clamp(0.05, 5000.0);
        // What is outside the limits already stays until it is changed.
        let limits = (*n.range.start()).min(*v)..=(*n.range.end()).max(*v);
        let mut drag = egui::DragValue::new(v)
            .range(limits)
            .speed(speed)
            .custom_formatter(move |x, _| format!("{}{unit}", thousands(x as i64)))
            .custom_parser(|s| s.chars().filter(|c| c.is_ascii_digit() || *c == '-').collect::<String>().parse().ok());
        drag = drag.update_while_editing(false);
        // A child of its own, because putting a widget into the rows would move the next one.
        let mut child = self.ui.new_child(egui::UiBuilder::new().id_salt(id).max_rect(field));
        child.style_mut().visuals.extreme_bg_color = Color32::from_rgb(40, 40, 60);
        child.put(field, drag);
        if let Some(max) = n.max {
            if r.width() > 330.0 && *v != max {
                let at = Rect::from_center_size(pos2(r.right() - 34.0, c.y), vec2(56.0, r.height()));
                let hit = self.ui.interact(at, id.with("max"), Sense::click());
                let color = if hit.hovered() { GOLD } else { GREY };
                text(self.ui.painter(), at.center(), Align2::CENTER_CENTER, 14.0, "MAX", color, 60.0);
                if hit.clicked() {
                    *v = max;
                }
            }
        }
        *v != before
    }

    pub fn number(&mut self, label: &str, help: &str, v: &mut i64, n: Number) -> bool {
        let (place, value) = self.labelled(label, help);
        let spread = (value.width() * 0.27).clamp(70.0, 130.0);
        self.stepper(place.response.id, value, v, &n, place.selected, spread)
    }

    /// One of several names between two arrows
    pub fn choice(&mut self, label: &str, help: &str, v: &mut usize, names: &[&str]) -> bool {
        let (place, value) = self.labelled(label, help);
        let before = *v;
        let id = place.response.id;
        let spread = (value.width() * 0.36).clamp(90.0, 190.0);
        let mut by = self.arrow(id.with("less"), value.center() - vec2(spread, 0.0), -1.0, place.selected);
        by += self.arrow(id.with("more"), value.center() + vec2(spread, 0.0), 1.0, place.selected);
        if place.selected {
            by += self.nav.keys.side.signum();
        }
        if place.activated(self.nav) {
            by += 1;
        }
        *v = (*v as i64 + by).rem_euclid(names.len() as i64) as usize;
        let name = names.get(*v).copied().unwrap_or("?");
        text(self.ui.painter(), value.center(), Align2::CENTER_CENTER, TEXT, name, WHITE, spread * 2.0 - 40.0);
        *v != before
    }

    /// Two names side by side, the chosen one underlined
    pub fn switch(&mut self, label: &str, help: &str, v: &mut bool, names: [&str; 2]) -> bool {
        let (place, value) = self.labelled(label, help);
        let before = *v;
        let seed = self.nav.next as i32;
        for (i, name) in names.iter().enumerate() {
            let x = value.center().x + (i as f32 - 0.5) * (value.width() * 0.42).min(210.0);
            let hit = Rect::from_center_size(pos2(x, value.center().y), vec2(190.0, ROW));
            let r = self.ui.interact(hit, place.response.id.with(i), Sense::click());
            let p = self.ui.painter();
            if (i == 1) == *v {
                let w = text_width(p, TEXT, name);
                underline(p, x - w / 2.0, value.center().y + 8.0, w, 80 + seed);
            }
            let color = if r.hovered() { GOLD } else { WHITE };
            text(p, hit.center(), Align2::CENTER_CENTER, TEXT, name, color, 190.0);
            if r.clicked() {
                *v = i == 1;
            }
        }
        if place.selected && self.nav.keys.side != 0 {
            *v = self.nav.keys.side > 0;
        } else if place.activated(self.nav) {
            *v = !*v;
        }
        *v != before
    }

    /// A row that opens or does something. The value says what it is about.
    pub fn action(&mut self, label: &str, help: &str, value_text: &str) -> bool {
        let (place, value) = self.labelled(label, help);
        let hot = place.selected || place.response.hovered();
        let p = self.ui.painter();
        text(p, value.center(), Align2::CENTER_CENTER, TEXT, value_text, WHITE, value.width() - 90.0);
        triangle(p, pos2(value.right() - 26.0, value.center().y), 6.0, 1.0, if hot { GOLD } else { GREY });
        place.activated(self.nav)
    }

    pub fn info(&mut self, label: &str, help: &str, value_text: &str) {
        let (_, value) = self.labelled(label, help);
        text(self.ui.painter(), value.center(), Align2::CENTER_CENTER, TEXT, value_text, GREY, value.width() - 40.0);
    }

    pub fn edit(&mut self, label: &str, help: &str, v: &mut String, hint: &str, focus: bool) -> bool {
        let (place, value) = self.labelled(label, help);
        let edit = egui::TextEdit::singleline(v)
            .frame(false)
            .hint_text(egui::RichText::new(tr(hint)).color(GREY))
            .horizontal_align(egui::Align::Center)
            .vertical_align(egui::Align::Center)
            .margin(egui::Margin::ZERO);
        let field = value.shrink2(vec2(30.0, 4.0));
        let mut child = self.ui.new_child(egui::UiBuilder::new().id_salt(place.response.id).max_rect(field));
        let r = child.put(field, edit);
        if focus || place.response.clicked() || place.selected && self.nav.keys.enter {
            r.request_focus();
        }
        if r.has_focus() {
            self.nav.at = self.nav.next - 1;
        } else if r.lost_focus() && self.ui.input(|i| i.key_pressed(egui::Key::Enter)) {
            self.nav.at = self.nav.next; // on to the next row, such as the first one found
        }
        r.changed()
    }

    pub fn heading(&mut self, s: &str, small: &str) {
        self.ui.add_space(4.0);
        let (r, _) = self.ui.allocate_exact_size(vec2(self.ui.available_width(), 32.0), Sense::hover());
        let p = self.ui.painter();
        let at = pos2(r.left() + 20.0, r.center().y);
        let w = text(p, at, Align2::LEFT_CENTER, 17.0, s, WHITE, r.width() * 0.6);
        let left = r.width() - w - 60.0;
        text(p, at + vec2(w + 14.0, 1.0), Align2::LEFT_CENTER, 13.0, small, rgb(0.88, 0.90, 0.90), left);
    }

    pub fn space(&mut self) {
        self.ui.add_space(10.0);
    }

    /// A line over the whole width, for lists to choose from
    pub fn line(&mut self, name: &str, small: &str, help: &str, chosen: bool) -> bool {
        let width = self.ui.available_width();
        let place = self.place(vec2(width, 38.0), help);
        if !self.ui.is_rect_visible(place.rect) {
            return false;
        }
        let r = Rect::from_min_max(place.rect.min + vec2(50.0, 0.0), place.rect.max - vec2(12.0, 5.0));
        let p = self.ui.painter();
        stroke(p, r, BLACK, BLACK, 18.0, 0.0, 60 + self.nav.next as i32);
        let at = pos2(r.left() + 26.0, r.center().y);
        if chosen {
            underline(p, at.x, at.y + 6.0, text_width(p, 17.0, name).min(r.width() * 0.6), 7);
        }
        let hot = place.selected || place.response.hovered();
        let w = text(p, at, Align2::LEFT_CENTER, 17.0, name, WHITE, r.width() - 60.0);
        let right = pos2(r.right() - 14.0, r.center().y);
        text(p, right, Align2::RIGHT_CENTER, 14.0, small, if hot { GOLD } else { GREY }, r.width() - w - 60.0);
        if place.selected {
            cursor(p, pos2(place.rect.left() + 30.0, r.center().y));
        }
        place.activated(self.nav)
    }

    /* ---- tiles ---- */

    /// Lays `n` tiles out in columns. `tile` draws the one with the given index.
    pub fn tiles(&mut self, n: usize, columns: usize, mut tile: impl FnMut(&mut Rows, usize, Rect)) {
        let width = self.ui.available_width();
        let each = (width - 50.0 - 12.0) / columns as f32;
        for line in 0..n.div_ceil(columns) {
            let (r, _) = self.ui.allocate_exact_size(vec2(width, 42.0), Sense::hover());
            for c in 0..columns {
                let i = line * columns + c;
                if i < n {
                    let min = pos2(r.left() + 50.0 + c as f32 * each, r.top());
                    tile(self, i, Rect::from_min_size(min, vec2(each - if c + 1 < columns { 26.0 } else { 0.0 }, 36.0)));
                }
            }
        }
    }

    fn tile(&mut self, r: Rect, help: &str) -> Place {
        let id = self.ui.id().with(("tile", self.nav.next));
        let response = self.ui.interact(r, id, Sense::click());
        let place = self.register(r, response, help);
        let p = self.ui.painter();
        stroke(p, r, BLACK, BLACK, 18.0, 0.0, 60 + self.nav.next as i32);
        if place.selected {
            cursor(p, pos2(r.left() - 8.0, r.center().y));
        }
        place
    }

    pub fn tile_number(&mut self, r: Rect, name: &str, help: &str, v: &mut i64, n: Number) -> bool {
        let place = self.tile(r, help);
        let color = if *v > 0 { WHITE } else { GREY };
        let at = pos2(r.left() + 20.0, r.center().y);
        text(self.ui.painter(), at, Align2::LEFT_CENTER, 17.0, name, color, r.width() - 150.0);
        let field = Rect::from_min_max(pos2(r.right() - 122.0, r.top()), r.max);
        self.stepper(place.response.id, field, v, &n, place.selected, 44.0)
    }

    pub fn tile_switch(&mut self, r: Rect, name: &str, help: &str, v: &mut bool) -> bool {
        let place = self.tile(r, help);
        let p = self.ui.painter();
        let at = pos2(r.left() + 20.0, r.center().y);
        if *v {
            underline(p, at.x, at.y + 6.0, text_width(p, 17.0, name).min(r.width() - 36.0), self.nav.next as i32);
        }
        text(p, at, Align2::LEFT_CENTER, 17.0, name, if *v { WHITE } else { GREY }, r.width() - 30.0);
        let toggled = place.activated(self.nav);
        *v ^= toggled;
        toggled
    }

    /// Names in a black band, one of them chosen
    pub fn chips(&mut self, names: &[&str], chosen: usize) -> usize {
        let width = self.ui.available_width();
        let (r, _) = self.ui.allocate_exact_size(vec2(width, 40.0), Sense::hover());
        let band = Rect::from_min_max(r.min + vec2(24.0, 0.0), r.max - vec2(12.0, 6.0));
        let p = self.ui.painter().clone();
        stroke(&p, band, rgb(0.12, 0.12, 0.13), rgb(0.12, 0.12, 0.13), 26.0, 0.0, 6);
        tabs(self.ui, &p, band.shrink2(vec2(24.0, 0.0)), names, chosen, 16.0)
    }
}

/// Names in a row with an orange stroke under the chosen one. Returns the one to choose.
pub fn tabs(ui: &Ui, p: &egui::Painter, r: Rect, names: &[&str], chosen: usize, size: f32) -> usize {
    let total: f32 = names.iter().map(|n| text_width(p, size, n)).sum();
    let gap = ((r.width() - total) / names.len() as f32).clamp(6.0, 26.0);
    let mut x = r.left();
    let mut out = chosen;
    for (i, name) in names.iter().enumerate() {
        let w = text_width(p, size, name);
        let hit = Rect::from_min_size(pos2(x - gap / 2.0, r.top()), vec2(w + gap, r.height()));
        let id = ui.id().with(("tab", names[0], i));
        let response = ui.interact(hit, id, Sense::click());
        if i == chosen {
            underline(p, x + 1.0, r.center().y + size * 0.42, w * 0.9, 8 + i as i32);
        }
        let color = if i == chosen { WHITE } else if response.hovered() { GOLD } else { rgb(0.82, 0.82, 0.84) };
        text(p, pos2(x, r.center().y), Align2::LEFT_CENTER, size, name, color, w + 4.0);
        if response.clicked() {
            out = i;
        }
        x += w + gap;
    }
    out
}

/// A purple stroke that can be pressed
pub fn button(ui: &Ui, r: Rect, name: &str, color: Color32, enabled: bool, seed: i32) -> bool {
    let response = ui.interact(r, ui.id().with(("button", name, seed)), Sense::click());
    let hot = enabled && response.hovered();
    let light = if hot { 0.10 } else { 0.0 };
    let (a, b) = if enabled {
        (rgb(0.31 + light, 0.22 + light, 0.52 + light), rgb(0.40 + light, 0.29 + light, 0.55 + light))
    } else {
        (rgb(0.36, 0.36, 0.46), rgb(0.42, 0.42, 0.48))
    };
    stroke(ui.painter(), r, a, b, 14.0, 0.0, 95 + seed);
    let color = if enabled { color } else { rgb(0.62, 0.62, 0.68) };
    text(ui.painter(), r.center() + vec2(4.0, 0.0), Align2::CENTER_CENTER, TEXT, name, color, r.width() - 30.0);
    if hot {
        cursor(ui.painter(), pos2(r.left() + 8.0, r.center().y));
    }
    enabled && response.clicked()
}
