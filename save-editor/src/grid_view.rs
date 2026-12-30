//! The Sphere Grid to look at and to walk on. The mouse drags and zooms it; the arrow keys go from node to node.

use crate::look::{self, Keys};
use crate::save::grid::{is_lock, kind_group, kind_name, GRID_PEOPLE};
use crate::save::{FfxSave, CHARACTER_NAMES};
use crate::words::{say, tr};
use eframe::egui::{self, pos2, vec2, Align2, Color32, Pos2, Rect, Sense, Stroke, Ui, Vec2};

#[derive(Default)]
pub struct GridView {
    pub person: usize,
    pub node: usize,
    zoom: f32,
    center: Vec2,
    /// The view goes to the node of the person when it opens or someone else is chosen
    placed: bool,
}

pub enum Wish {
    Nothing,
    Toggle(usize),
    ChangeKind(usize),
}

const GROUP: [Color32; 5] = [
    Color32::from_rgb(58, 62, 78),   // empty
    Color32::from_rgb(120, 120, 128), // lock
    Color32::from_rgb(196, 120, 214), // command
    Color32::from_rgb(92, 196, 120), // HP, MP
    Color32::from_rgb(92, 158, 226), // stat
];

impl GridView {
    pub fn open(person: usize) -> Self {
        Self { person: person.min(GRID_PEOPLE - 1), zoom: 1.0, ..Self::default() }
    }

    pub fn choose(&mut self, person: usize) {
        self.person = person;
        self.placed = false;
    }

    /// After a walk: shows where it ended.
    pub fn follow(&mut self) {
        self.placed = false;
    }

    pub fn show(&mut self, ui: &mut Ui, r: Rect, save: &FfxSave, keys: Keys) -> Wish {
        let nodes = save.grid().nodes;
        let at = |i: usize| vec2(nodes[i].0 as f32, nodes[i].1 as f32);
        if !self.placed {
            self.node = save.node_position(self.person);
            self.center = at(self.node);
            self.placed = true;
        }
        self.walk(save, keys);

        let response = ui.interact(r, ui.id().with("grid"), Sense::click_and_drag());
        self.center -= response.drag_delta() / self.zoom;
        if response.hovered() {
            let (scroll, pinch) = ui.input(|i| (i.smooth_scroll_delta.y, i.zoom_delta()));
            let zoom = (self.zoom * pinch * (scroll * 0.004).exp()).clamp(0.18, 2.5);
            if let Some(p) = response.hover_pos() {
                // What is under the pointer stays there.
                self.center += (p - r.center()) * (1.0 / self.zoom - 1.0 / zoom);
            }
            self.zoom = zoom;
        }
        self.center = self.center.clamp(vec2(-1600.0, -1700.0), vec2(1600.0, 1700.0));

        let p = ui.painter().with_clip_rect(r);
        p.rect_filled(r, 0.0, Color32::from_rgb(20, 22, 44));
        let screen = |v: Vec2| r.center() + (v - self.center) * self.zoom;
        let mine = |i: usize| save.node(i).is_some_and(|n| n.1 & (1 << self.person) != 0);
        for l in save.grid().links {
            let (a, b) = (l.0 as usize, l.1 as usize);
            let color = if mine(a) && mine(b) { look::GOLD } else { Color32::from_rgb(70, 76, 110) };
            let width = if mine(a) && mine(b) { 3.0 } else { 1.5 } * self.zoom.clamp(0.5, 1.4);
            let points = if (l.2 as usize) < nodes.len() { arc(at(a), at(b), at(l.2 as usize)) } else { vec![at(a), at(b)] };
            let line: Vec<Pos2> = points.into_iter().map(screen).collect();
            if r.intersects(Rect::from_points(&line).expand(2.0)) {
                p.add(egui::Shape::line(line, Stroke::new(width, color)));
            }
        }
        let size = 15.0 * self.zoom.max(0.28);
        let mut hit = None;
        for i in 0..nodes.len() {
            let Some((kind, _)) = save.node(i) else {
                continue;
            };
            let c = screen(at(i));
            if !r.expand(40.0).contains(c) {
                continue;
            }
            let group = kind_group(kind) as usize;
            let size = if group == 0 { size * 0.6 } else { size };
            let color = if mine(i) || group == 1 { GROUP[group] } else { GROUP[group].gamma_multiply(0.55) };
            if mine(i) {
                p.circle_filled(c, size + 3.5 * self.zoom.max(0.5), look::GOLD);
            }
            if group == 1 {
                p.rect_filled(Rect::from_center_size(c, Vec2::splat(size * 1.7)), 2.0, color);
            } else {
                p.circle_filled(c, size, color);
            }
            if self.zoom > 0.75 && group > 0 {
                let below = c + vec2(0.0, size + 9.0 * self.zoom);
                look::text(&p, below, Align2::CENTER_CENTER, 11.0 * self.zoom.min(1.3), kind_name(kind), look::WHITE, 200.0);
            }
            let near = response.interact_pointer_pos().map_or(f32::MAX, |m| m.distance(c));
            if near < (size + 6.0).max(12.0) && hit.is_none_or(|(_, d)| near < d) {
                hit = Some((i, near));
            }
        }
        for who in (0..GRID_PEOPLE).filter(|&w| w != self.person).chain([self.person]) {
            let c = screen(at(save.node_position(who)));
            if r.contains(c) && save.party_member(who).in_party() {
                let color = if who == self.person { look::GOLD } else { look::GREY };
                look::text(&p, c - vec2(0.0, size + 13.0), Align2::CENTER_CENTER, 14.0, CHARACTER_NAMES[who], color, 120.0);
            }
        }
        p.circle_stroke(screen(at(self.node)), size + 8.0, Stroke::new(2.5_f32, look::WHITE));

        let mut wish = Wish::Nothing;
        if let (true, Some((i, _))) = (response.clicked(), hit) {
            if i == self.node {
                wish = Wish::Toggle(i);
            }
            self.node = i;
        }
        if keys.enter {
            wish = Wish::Toggle(self.node);
        }
        match self.bar(ui, r, save, mine(self.node)) {
            Wish::Nothing => wish,
            other => other,
        }
    }

    /// What the chosen node is, at the bottom of the picture
    fn bar(&self, ui: &Ui, r: Rect, save: &FfxSave, mine: bool) -> Wish {
        let Some((kind, who)) = save.node(self.node) else {
            return Wish::Nothing;
        };
        let bar = Rect::from_min_max(pos2(r.left(), r.bottom() - 40.0), r.max);
        let p = ui.painter();
        p.rect_filled(bar, 0.0, look::BLACK);
        let left = bar.left_center() + vec2(18.0, 0.0);
        let w = look::text(p, left, Align2::LEFT_CENTER, 17.0, kind_name(kind), look::WHITE, 220.0);
        let names: Vec<_> = (0..GRID_PEOPLE).filter(|i| who & (1 << i) != 0).map(|i| CHARACTER_NAMES[i]).collect();
        let state = if is_lock(kind) {
            tr("Closed. Change it to open the way.").to_string()
        } else if names.is_empty() {
            tr("Nobody has activated it.").to_string()
        } else {
            say("Activated by {}.", &[&names.join(", ")])
        };
        look::text(p, left + vec2(w + 18.0, 0.0), Align2::LEFT_CENTER, 14.0, &state, look::GREY, bar.width() - w - 380.0);
        let place = |x: f32| Rect::from_min_size(pos2(bar.right() - x, bar.top() + 4.0), vec2(150.0, 32.0));
        let name = if mine { "Give up" } else { "Activate" };
        if look::button(ui, place(326.0), name, look::GOLD, !is_lock(kind), 31) {
            return Wish::Toggle(self.node);
        }
        if look::button(ui, place(164.0), "Change...", look::WHITE, true, 32) {
            return Wish::ChangeKind(self.node);
        }
        Wish::Nothing
    }

    fn walk(&mut self, save: &FfxSave, keys: Keys) {
        let way = vec2(keys.side.signum() as f32, keys.down as i32 as f32 - keys.up as i32 as f32);
        if way == Vec2::ZERO {
            return;
        }
        let nodes = save.grid().nodes;
        let here = vec2(nodes[self.node].0 as f32, nodes[self.node].1 as f32);
        let linked = |i: usize| {
            save.grid().links.iter().any(|l| (l.0 as usize, l.1 as usize) == (i, self.node) || (l.1 as usize, l.0 as usize) == (i, self.node))
        };
        // Straight ahead is better than near, and a link better than a jump.
        let best = (0..nodes.len())
            .filter(|&i| i != self.node && save.node(i).is_some())
            .filter_map(|i| {
                let d = vec2(nodes[i].0 as f32, nodes[i].1 as f32) - here;
                let ahead = d.normalized().dot(way);
                (ahead > 0.45).then(|| (i, d.length() * (2.2 - ahead) * if linked(i) { 0.3 } else { 1.0 }))
            })
            .min_by(|a, b| a.1.total_cmp(&b.1));
        if let Some((i, _)) = best {
            self.node = i;
            self.center = vec2(nodes[i].0 as f32, nodes[i].1 as f32);
        }
    }
}

/// The shorter way around the centre
fn arc(a: Vec2, b: Vec2, c: Vec2) -> Vec<Vec2> {
    let (va, vb) = (a - c, b - c);
    let mut turn = vb.angle() - va.angle();
    if turn > std::f32::consts::PI {
        turn -= std::f32::consts::TAU;
    } else if turn < -std::f32::consts::PI {
        turn += std::f32::consts::TAU;
    }
    (0..=8)
        .map(|i| {
            let t = i as f32 / 8.0;
            c + Vec2::angled(va.angle() + turn * t) * (va.length() + (vb.length() - va.length()) * t)
        })
        .collect()
}
