//! Who is in the party, and what it looks like at each station of the story.

use super::grid::GRID_PEOPLE;
use super::{ChapterPreset, FfxSave, OFF_EQUIPMENT, OFF_PARTY_MEMBERS, OFF_PARTY_SLOTS, PARTY_SLOT_COUNT, PARTY_SLOT_STRIDE, SAVE_SUMMARY_SIZE};
use super::{EQUIPMENT_COUNT, EQUIPMENT_STRIDE};

const IN_PARTY: u8 = 1;
const HAS_LEFT: u8 = 2;
const CANNOT_SWAP: u8 = 4;
const HAS_JOINED: u8 = 0x10;
const NOBODY: u8 = 0xFF;
const MEMBERS: usize = 20;
const FIRST_AEON: usize = 8;
const OFF_PARTY_BACKUP: usize = 0x20;

/// The party on arrival: characters, how many of the first aeons (Valefor, Ifrit, Ixion, Shiva, Bahamut), and about how many
/// spheres each character has used by then without fighting more than the way brings along.
const ON_ARRIVAL: [(&str, &[usize], usize, usize); 25] = [
    ("zanarkand-intro", &[0], 0, 0),
    ("baaj-ruins", &[0], 0, 0),
    ("besaid-beach", &[0, 4], 0, 2),
    ("besaid-village", &[0, 4], 0, 3),
    ("besaid-cloister", &[0, 4], 0, 4),
    ("ss-liki", &[0, 4, 5, 1, 3], 1, 8),
    ("kilika-port", &[0, 4, 5, 1, 3], 1, 10),
    ("kilika-woods", &[0, 4, 5, 1, 3], 1, 12),
    ("luca-stadium", &[0, 4, 5, 1, 3], 2, 18),
    ("miihen-highroad", &[0, 1, 2, 3, 4, 5], 2, 24),
    ("mushroom-rock", &[0, 1, 2, 3, 4, 5], 2, 28),
    ("djose-highroad", &[0, 1, 2, 3, 4, 5], 2, 32),
    ("moonflow", &[0, 1, 2, 3, 4, 5], 3, 36),
    ("guadosalam", &[0, 1, 2, 3, 4, 5, 6], 3, 40),
    ("farplane", &[0, 1, 2, 3, 4, 5, 6], 3, 40),
    ("thunder-plains", &[0, 1, 2, 3, 4, 5, 6], 3, 44),
    ("macalania-woods", &[0, 1, 2, 3, 4, 5, 6], 3, 50),
    ("macalania-lake", &[0, 1, 2, 3, 4, 5, 6], 3, 54),
    ("bikanel-desert", &[0, 2, 4, 3, 5, 6], 4, 60),
    ("airship-bridge", &[0, 2, 4, 3, 5, 6], 4, 66),
    ("bevelle-bridge", &[0, 1, 2, 3, 4, 5, 6], 5, 72),
    ("calm-lands", &[0, 1, 2, 3, 4, 5, 6], 5, 80),
    ("mt-gagazet", &[0, 1, 2, 3, 4, 5, 6], 5, 90),
    ("zanarkand-ruins", &[0, 1, 2, 3, 4, 5, 6], 5, 100),
    ("inside-sin", &[0, 1, 2, 3, 4, 5, 6], 5, 115),
];

impl FfxSave {
    fn flags_at(id: usize) -> usize {
        SAVE_SUMMARY_SIZE + OFF_PARTY_SLOTS + id * PARTY_SLOT_STRIDE + 0x2C
    }

    /// Three in front, then the reserve
    pub fn members(&self) -> Vec<u8> {
        let at = SAVE_SUMMARY_SIZE + OFF_PARTY_MEMBERS;
        self.raw[at..at + MEMBERS].to_vec()
    }

    fn set_members(&mut self, order: &[u8]) {
        let at = SAVE_SUMMARY_SIZE + OFF_PARTY_MEMBERS;
        self.raw[at..at + MEMBERS].fill(NOBODY);
        self.raw[at..at + order.len()].copy_from_slice(order);
        // The list of saves shows the same faces.
        self.raw[0x05..0x0C].fill(NOBODY);
        for (i, &who) in order.iter().take(7).enumerate() {
            self.raw[0x05 + i] = who;
        }
    }

    /// Lets someone in or out as the game does: the flag of the member and, for the characters, the list of the party
    /// (MsSetSavePlyJoin in src/game/battle/ms_save.c). An empty place in front is filled from the reserve. The last
    /// character cannot leave.
    pub fn set_in_party(&mut self, id: usize, on: bool) {
        let mut order: Vec<u8> = self.members().into_iter().filter(|&m| (m as usize) < FIRST_AEON).collect();
        if id < FIRST_AEON {
            let known = order.contains(&(id as u8));
            if on && !known {
                order.push(id as u8);
            } else if !on {
                if order.iter().all(|&m| m as usize == id) {
                    return;
                }
                order.retain(|&m| m as usize != id);
            }
            self.set_members(&order);
        }
        let flags = &mut self.raw[Self::flags_at(id)];
        if !on {
            *flags &= !(IN_PARTY | CANNOT_SWAP);
            return;
        }
        *flags = (*flags | IN_PARTY | HAS_JOINED) & !HAS_LEFT;
        for i in 0..EQUIPMENT_COUNT {
            let at = SAVE_SUMMARY_SIZE + OFF_EQUIPMENT + i * EQUIPMENT_STRIDE;
            if self.raw[at + 2] != 0 && self.raw[at + 4] as usize == id {
                self.raw[at + 3] &= !super::gear::HIDDEN;
            }
        }
    }

    /// Brings the party up to what it is like at that point of the story. Nobody leaves and nobody gets weaker.
    pub fn party_for(&mut self, preset: &ChapterPreset) {
        let Some(&(_, people, aeons, spheres)) = ON_ARRIVAL.iter().find(|a| a.0 == preset.id) else {
            return;
        };
        for &id in people {
            self.set_in_party(id, true);
        }
        for id in FIRST_AEON..FIRST_AEON + aeons {
            self.set_in_party(id, true);
        }
        for id in 0..PARTY_SLOT_COUNT {
            self.raw[Self::flags_at(id)] &= !CANNOT_SWAP;
        }
        for &id in people.iter().filter(|&&id| id < GRID_PEOPLE) {
            self.advance(id, spheres);
        }
        self.raw[SAVE_SUMMARY_SIZE + OFF_PARTY_BACKUP] = 0;
        self.heal_all();
    }
}

#[cfg(test)]
mod tests {
    use super::super::{find_preset, CHAPTER_PRESETS, OFF_SPHERE_GRID, SAVE_FILE_SIZE};
    use super::*;

    fn alone() -> FfxSave {
        let mut save = FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap();
        for (i, n) in save.grid().nodes.iter().enumerate() {
            save.raw[SAVE_SUMMARY_SIZE + OFF_SPHERE_GRID + i * 2] = n.2;
        }
        save.set_members(&[0]);
        save.raw[FfxSave::flags_at(0)] = IN_PARTY | HAS_JOINED | CANNOT_SWAP;
        save
    }

    #[test]
    fn every_station_has_a_party() {
        assert!(CHAPTER_PRESETS.iter().zip(ON_ARRIVAL).all(|(p, a)| p.id == a.0));
    }

    #[test]
    fn joining_and_leaving() {
        let mut save = alone();
        save.set_in_party(0, false);
        assert_eq!(save.members()[0], 0, "someone has to stay");
        for id in [4, 5, 1, 9] {
            save.set_in_party(id, true);
        }
        assert_eq!(save.members()[..5], [0, 4, 5, 1, NOBODY]);
        assert!(save.party_member(9).in_party());
        save.set_in_party(4, false);
        assert_eq!(save.members()[..4], [0, 5, 1, NOBODY]);
        assert!(!save.party_member(4).in_party() && save.party_member(4).has_joined());
        assert_eq!(save.raw[0x05..0x0C], [0, 5, 1, NOBODY, NOBODY, NOBODY, NOBODY]);
    }

    #[test]
    fn the_party_grows_but_never_shrinks() {
        let mut save = alone();
        save.party_for(find_preset("calm-lands").unwrap());
        assert_eq!((0..7).filter(|&i| save.party_member(i).in_party()).count(), 7);
        assert!(save.party_member(12).in_party() && !save.party_member(13).in_party());
        let strong = save.values(0);
        save.party_for(find_preset("baaj-ruins").unwrap());
        assert_eq!(save.values(0), strong);
        assert_eq!(save.members().iter().filter(|&&m| m != NOBODY).count(), 7);
    }
}
