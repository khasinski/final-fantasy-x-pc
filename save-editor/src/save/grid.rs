//! The Sphere Grid and what follows from it. When a save is loaded, the game computes everyone's HP, MP and stats from
//! the base values, the activated nodes and the equipment (eiAbmParaGet in src/game/abm/abmap_data.c, MsSetSaveParam in
//! src/game/battle/ms_save.c). The same is done here, so that what the editor shows is what the game will have.

use super::tables::{GridLayout, AEON_GROWTH, AEON_LEAST, GRIDS, NODE_KINDS};
use super::{ability_name, FfxSave, OFF_PARTY_SLOTS, OFF_SPHERE_GRID, PARTY_SLOT_COUNT, PARTY_SLOT_STRIDE, SAVE_SUMMARY_SIZE};
use std::collections::VecDeque;

/// Characters who have a place on the grid
pub const GRID_PEOPLE: usize = 7;
pub const NODE_EMPTY: u8 = 1;
const NODE_NONE: u8 = 0xFF;
const KIND_COMMAND: u16 = 0x400;
const KIND_LOCK: u16 = 0x8000;
const NODE_CAPACITY: usize = 0x500;
const OFF_LINKS: usize = OFF_SPHERE_GRID + NODE_CAPACITY * 2;
const OFF_POSITIONS: usize = OFF_LINKS + NODE_CAPACITY;
const COMMAND_BASE: u16 = 0x3000;
const YUNA: usize = 1;
const FIRST_AEON: usize = 8;

/// What the values of a character add up to: HP, MP and the eight stats
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Values {
    pub hp: i32,
    pub mp: i32,
    pub stats: [i32; 8],
}

impl Values {
    fn add(mut self, other: &Values) -> Values {
        self.hp += other.hp;
        self.mp += other.mp;
        for (a, b) in self.stats.iter_mut().zip(other.stats) {
            *a += b;
        }
        self
    }

    fn within(mut self, hp: i32, mp: i32) -> Values {
        self.hp = self.hp.clamp(0, hp);
        self.mp = self.mp.clamp(0, mp);
        for (i, v) in self.stats.iter_mut().enumerate() {
            *v = (*v).clamp(if i == 6 { 0 } else { 1 }, 255);
        }
        self
    }
}

pub fn kind_name(kind: u8) -> &'static str {
    NODE_KINDS.get(kind as usize).map_or("", |k| k.0)
}

pub fn is_lock(kind: u8) -> bool {
    NODE_KINDS.get(kind as usize).is_some_and(|k| k.1 & KIND_LOCK != 0)
}

/// Icon group for drawing: 0 empty, 1 a lock, 2 a command, 3 HP and MP, 4 a stat
pub fn kind_group(kind: u8) -> u8 {
    match NODE_KINDS.get(kind as usize) {
        Some(k) if k.1 & KIND_LOCK != 0 => 1,
        Some(k) if k.1 & KIND_COMMAND != 0 => 2,
        Some(k) if k.1 & 0x300 != 0 => 3,
        Some(k) if k.1 != 0 => 4,
        _ => 0,
    }
}

impl FfxSave {
    /// 0 the original grid, 1 the Standard and 2 the Expert grid of the later releases
    pub fn grid_type(&self) -> usize {
        ((self.menu_options() >> 14) & 3).min(2) as usize
    }

    pub fn grid(&self) -> &'static GridLayout {
        &GRIDS[self.grid_type()]
    }

    /// What a node holds now, and who has activated it (one bit per character). None for the centre of an arc.
    pub fn node(&self, i: usize) -> Option<(u8, u8)> {
        let at = SAVE_SUMMARY_SIZE + OFF_SPHERE_GRID + i * 2;
        (self.grid().nodes[i].2 != NODE_NONE && self.raw[at] != NODE_NONE).then(|| (self.raw[at], self.raw[at + 1]))
    }

    pub fn node_position(&self, id: usize) -> usize {
        (self.rd_u16(SAVE_SUMMARY_SIZE + OFF_POSITIONS + id * 2) as usize).min(self.grid().nodes.len() - 1)
    }

    pub fn set_node_position(&mut self, id: usize, node: usize) {
        self.wr_u16(SAVE_SUMMARY_SIZE + OFF_POSITIONS + id * 2, node as u16);
    }

    pub fn activated(&self, id: usize) -> usize {
        (0..self.grid().nodes.len()).filter(|&i| self.node(i).is_some_and(|n| n.1 & (1 << id) != 0)).count()
    }

    /// Changes what a node holds, for everyone. Whoever has activated it gets the new value.
    pub fn set_node_kind(&mut self, i: usize, kind: u8) {
        let Some((old, who)) = self.node(i) else {
            return;
        };
        let who = if is_lock(kind) { 0 } else { who };
        self.raw[SAVE_SUMMARY_SIZE + OFF_SPHERE_GRID + i * 2] = kind;
        self.raw[SAVE_SUMMARY_SIZE + OFF_SPHERE_GRID + i * 2 + 1] = who;
        for id in 0..GRID_PEOPLE {
            self.follow_command(id, old);
            self.follow_command(id, kind);
        }
        self.refresh();
    }

    pub fn activate(&mut self, id: usize, i: usize, on: bool) {
        self.put_node(id, i, on);
        self.refresh();
    }

    fn put_node(&mut self, id: usize, i: usize, on: bool) {
        let Some((kind, who)) = self.node(i).filter(|n| !is_lock(n.0)) else {
            return;
        };
        let who = if on { who | 1 << id } else { who & !(1 << id) };
        self.raw[SAVE_SUMMARY_SIZE + OFF_SPHERE_GRID + i * 2 + 1] = who;
        for (n, link) in self.grid().links.iter().enumerate() {
            let other = if link.0 as usize == i { link.1 } else { link.0 } as usize;
            if (link.0 as usize == i || link.1 as usize == i) && n < NODE_CAPACITY {
                let walked = on && self.node(other).is_some_and(|o| o.1 & (1 << id) != 0);
                let mask = &mut self.raw[SAVE_SUMMARY_SIZE + OFF_LINKS + n];
                *mask = if walked { *mask | 1 << id } else { *mask & !(1 << id) };
            }
        }
        self.follow_command(id, kind);
    }

    /// The game only ever adds commands from the grid, so a node that is given up has to take its command along.
    fn follow_command(&mut self, id: usize, kind: u8) {
        let Some(k) = NODE_KINDS.get(kind as usize).filter(|k| k.1 & KIND_COMMAND != 0) else {
            return;
        };
        let has = (0..self.grid().nodes.len())
            .filter_map(|i| self.node(i))
            .any(|(other, who)| other == kind && who & (1 << id) != 0);
        let bit = (k.2 - COMMAND_BASE) as usize;
        let byte = &mut self.raw[SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE + 0x3E + bit / 8];
        *byte = if has { *byte | 1 << (bit % 8) } else { *byte & !(1 << (bit % 8)) };
    }

    /// Walks on from the start of a character until `count` nodes that give something are activated: always the
    /// nearest one next, never through a lock. What is activated already stays and counts. Returns the new number.
    pub fn advance(&mut self, id: usize, count: usize) -> usize {
        let grid = self.grid();
        let mut beside = vec![Vec::new(); grid.nodes.len()];
        for l in grid.links {
            beside[l.0 as usize].push(l.1 as usize);
            beside[l.1 as usize].push(l.0 as usize);
        }
        let gives = |save: &Self, i: usize| save.node(i).is_some_and(|n| kind_group(n.0) >= 2);
        let mut have = (0..grid.nodes.len()).filter(|&i| gives(self, i) && self.node(i).unwrap().1 & (1 << id) != 0).count();
        let start = grid.start[id].0 as usize;
        let mut seen = vec![false; grid.nodes.len()];
        let mut next = VecDeque::from([start]);
        seen[start] = true;
        let mut last = None;
        while let Some(i) = next.pop_front() {
            if have >= count {
                break;
            }
            let Some((kind, who)) = self.node(i).filter(|n| !is_lock(n.0)) else {
                continue;
            };
            if who & (1 << id) == 0 && kind_group(kind) >= 2 {
                self.put_node(id, i, true);
                have += 1;
                last = Some(i);
            }
            for &n in &beside[i] {
                if !std::mem::replace(&mut seen[n], true) {
                    next.push_back(n);
                }
            }
        }
        if let Some(i) = last {
            self.set_node_position(id, i);
        }
        self.refresh();
        have
    }

    /// Everything on the grid for one character. Locks open for all.
    pub fn complete_grid(&mut self, id: usize) {
        for i in 0..self.grid().nodes.len() {
            if let Some((kind, _)) = self.node(i) {
                if is_lock(kind) {
                    self.raw[SAVE_SUMMARY_SIZE + OFF_SPHERE_GRID + i * 2] = NODE_EMPTY;
                }
                self.put_node(id, i, true);
            }
        }
        self.refresh();
    }

    /// Back to where the character starts in a new game.
    pub fn reset_grid(&mut self, id: usize) {
        let grid = self.grid();
        for i in 0..grid.nodes.len() {
            if self.node(i).is_some_and(|n| n.1 & (1 << id) != 0) {
                self.put_node(id, i, false);
            }
        }
        for &i in grid.start[id].1 {
            self.put_node(id, i as usize, true);
        }
        self.set_node_position(id, grid.start[id].0 as usize);
        self.refresh();
    }

    /* ---- what the game makes of it ---- */

    fn base(&self, id: usize) -> Values {
        let at = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE;
        let mut stats = [0; 8];
        for (i, v) in stats.iter_mut().enumerate() {
            *v = self.raw[at + 0x0C + i] as i32;
        }
        Values { hp: self.rd_i32(at + 4), mp: self.rd_i32(at + 8), stats }
    }

    pub fn grid_bonus(&self, id: usize) -> Values {
        let mut sum = Values::default();
        if id >= GRID_PEOPLE {
            return sum;
        }
        for (kind, who) in (0..self.grid().nodes.len()).filter_map(|i| self.node(i)) {
            let Some(k) = NODE_KINDS.get(kind as usize).filter(|_| who & (1 << id) != 0) else {
                continue;
            };
            let amount = k.3 as i32;
            for (i, v) in sum.stats.iter_mut().enumerate() {
                *v += if k.1 & (1 << i) != 0 { amount } else { 0 };
            }
            sum.hp += if k.1 & 0x100 != 0 { amount * 50 } else { 0 };
            sum.mp += if k.1 & 0x200 != 0 { amount * 5 } else { 0 };
        }
        sum.stats = sum.stats.map(|v| v.min(255));
        sum
    }

    /// What a member has besides the base values and before the equipment: the grid, or for aeons Yuna's strength.
    fn bonus(&self, id: usize) -> Values {
        if id < FIRST_AEON {
            return self.grid_bonus(id);
        }
        let yuna = self.base(YUNA).add(&self.grid_bonus(YUNA)).within(9999, 999);
        let s = yuna.stats;
        let total = s[0] + s[1] + s[2] + s[3] + s[4] + s[6] + s[7] + yuna.hp / 100 + yuna.mp / 10;
        let g = &AEON_GROWTH[id - FIRST_AEON];
        // The table has no row for luck, which is Yuna's own.
        let grown = |row: usize, stat: usize| total / g[4 + row * 2] + s[stat] * g[5 + row * 2] / 10;
        let mut v = Values {
            hp: total * g[0] + yuna.hp * g[1] / 100,
            mp: total * g[2] / 10 + yuna.mp * g[3] / 100,
            stats: [grown(0, 0), grown(1, 1), grown(2, 2), grown(3, 3), grown(4, 4), s[5], grown(5, 6), grown(6, 7)],
        };
        let rank = (self.battle_count() / 30).min(20);
        if rank > 0 {
            let least = &AEON_LEAST[(rank as usize - 1) * 10 + id - FIRST_AEON].map(|x| x as i32);
            v.hp = v.hp.max(least[0]);
            v.mp = v.mp.max(least[1]);
            for (stat, row) in [(0, 2), (1, 3), (2, 4), (3, 5), (4, 6), (6, 7), (7, 8)] {
                v.stats[stat] = v.stats[stat].max(least[row]);
            }
        }
        v
    }

    /// Per cent that the equipment adds to HP and MP, and the limits it sets
    fn worn(&self, id: usize) -> (i32, i32, i32, i32) {
        let at = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE;
        let (mut hp, mut mp, mut most_hp, mut most_mp) = (0, 0, 9999, 999);
        for slot in [self.raw[at + 0x2D], self.raw[at + 0x2E]] {
            if slot as usize >= super::EQUIPMENT_COUNT {
                continue;
            }
            for name in self.equipment(slot as usize).abilities.iter().filter_map(|&a| ability_name(a)) {
                let per_cent = |s: &str| s.trim_end_matches('%').parse().unwrap_or(0);
                match name {
                    "Break HP Limit" => most_hp = 99_999,
                    "Break MP Limit" => most_mp = 9999,
                    _ if name.starts_with("HP +") => hp += per_cent(&name[4..]),
                    _ if name.starts_with("MP +") => mp += per_cent(&name[4..]),
                    _ => {}
                }
            }
        }
        (hp, mp, most_hp, most_mp)
    }

    /// The most HP and MP that this member can have with the present equipment
    pub fn limits(&self, id: usize) -> (i32, i32) {
        let (_, _, hp, mp) = self.worn(id);
        (hp, mp)
    }

    pub fn values(&self, id: usize) -> Values {
        let mut v = self.base(id).add(&self.bonus(id));
        let (hp, mp, most_hp, most_mp) = self.worn(id);
        v.hp += v.hp * hp / 100;
        v.mp += v.mp * mp / 100;
        v.within(most_hp, most_mp)
    }

    /// Writes the computed values into the save, as the game does after a change.
    pub fn refresh(&mut self) {
        for id in 0..PARTY_SLOT_COUNT {
            let v = self.values(id);
            let at = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE;
            self.wr_i32(at + 0x24, v.hp);
            self.wr_i32(at + 0x28, v.mp);
            self.wr_i32(at + 0x1C, self.rd_i32(at + 0x1C).clamp(0, v.hp));
            self.wr_i32(at + 0x20, self.rd_i32(at + 0x20).clamp(0, v.mp));
            for (i, s) in v.stats.iter().enumerate() {
                self.raw[at + 0x2F + i] = *s as u8;
            }
        }
    }

    /// Sets a stat through its base value. It cannot get lower than what the grid gives.
    pub fn set_stat(&mut self, id: usize, i: usize, value: u8) {
        let base = (value as i32 - self.bonus(id).stats[i]).clamp(0, 255);
        self.raw[SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE + 0x0C + i] = base as u8;
        self.refresh();
    }

    /// Sets the full HP and fills them up.
    pub fn set_full_hp(&mut self, id: usize, value: i32) {
        self.set_full(id, value, self.worn(id).0, self.bonus(id).hp, 4, 0x1C);
        self.refresh();
    }

    /// Sets the full MP and fills them up.
    pub fn set_full_mp(&mut self, id: usize, value: i32) {
        self.set_full(id, value, self.worn(id).1, self.bonus(id).mp, 8, 0x20);
        self.refresh();
    }

    fn set_full(&mut self, id: usize, value: i32, per_cent: i32, bonus: i32, base_at: usize, now_at: usize) {
        let mut before = value * 100 / (100 + per_cent);
        while before + before * per_cent / 100 < value {
            before += 1;
        }
        let at = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE;
        self.wr_i32(at + base_at, (before - bonus).max(0));
        self.wr_i32(at + now_at, value);
    }
}

#[cfg(test)]
mod tests {
    use super::super::SAVE_FILE_SIZE;
    use super::*;

    fn new_game(kind: u32) -> FfxSave {
        let mut save = FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap();
        save.set_menu_options(kind << 14);
        for (i, n) in save.grid().nodes.iter().enumerate() {
            save.raw[SAVE_SUMMARY_SIZE + OFF_SPHERE_GRID + i * 2] = n.2;
        }
        for id in 0..PARTY_SLOT_COUNT {
            let at = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE;
            save.raw[at + 0x2D..at + 0x2F].fill(0xFF);
        }
        for id in 0..GRID_PEOPLE {
            save.reset_grid(id);
        }
        save
    }

    #[test]
    fn everyone_can_walk_on_every_grid() {
        for kind in 0..3 {
            let mut save = new_game(kind);
            for id in 0..GRID_PEOPLE {
                let before = save.values(id);
                // Locks end the way sooner on the Expert grid.
                assert!(save.advance(id, 20) >= 20, "grid {kind}, character {id}");
                assert!(save.node(save.node_position(id)).unwrap().1 & (1 << id) != 0);
                assert_ne!(save.values(id), before);
                assert!((0..save.grid().nodes.len()).filter_map(|i| save.node(i)).all(|n| !is_lock(n.0) || n.1 == 0));
                save.reset_grid(id);
                assert_eq!(save.values(id), before);
            }
        }
    }

    #[test]
    fn commands_come_and_go_with_their_nodes() {
        let mut save = new_game(0);
        let cure = (0..828).find(|&i| kind_name(save.node(i).unwrap().0) == "Cure").unwrap();
        let bit = |save: &FfxSave| {
            let at = SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + 0x3E;
            save.raw[at + 0x2B / 8] >> (0x2B % 8) & 1
        };
        save.activate(0, cure, true);
        assert_eq!(bit(&save), 1);
        save.set_node_kind(cure, NODE_EMPTY);
        assert_eq!(bit(&save), 0);
    }

    #[test]
    fn values_can_go_up_and_down_again() {
        let mut save = new_game(0);
        save.complete_grid(0);
        save.max_member(0);
        assert_eq!(save.values(0), Values { hp: 9999, mp: 999, stats: [255; 8] });
        let least = save.grid_bonus(0).stats[4].max(200);
        save.set_stat(0, 4, least as u8);
        assert_eq!(save.values(0).stats[4], least);
        save.reset_grid(1);
        save.set_full_hp(1, 475);
        save.set_stat(8, 0, 90);
        assert_eq!(save.values(8).stats[0], 90);
    }
}
