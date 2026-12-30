//! Equipment as the game makes it: its name and model follow from the abilities, the slots and the owner
//! (MsWeaponNameNum in src/game/battle/ms_item_name.c). A change of abilities has to be followed by `rename`.

use super::tables::GEAR_NAMES;
use super::{EquipmentSlot, FfxSave, EQUIPMENT_COUNT, SLOT_EMPTY};

const NAME_BASE: u16 = 0x5000;
pub const UNEQUIPPED: u8 = 0xFF;

/// Bits of `EquipmentSlot::flags`
pub const HIDDEN: u8 = 1 << 1;

impl EquipmentSlot {
    /// Name and model for what is on it now. The aeons' own equipment has none.
    pub fn rename(&mut self) {
        let number = if self.kind == 0 { weapon_name(self) } else { armour_name(self) };
        if let Some(row) = GEAR_NAMES[(number - NAME_BASE) as usize].get(self.owner as usize) {
            self.name_id = number;
            self.model = row.0;
        }
    }

    pub fn title(&self) -> &'static str {
        let row = self.name_id.checked_sub(NAME_BASE).and_then(|i| GEAR_NAMES.get(i as usize));
        row.and_then(|r| r.get(self.owner as usize)).map_or("?", |r| r.1)
    }
}

impl FfxSave {
    /// Adds a piece with free slots in the first empty place. Returns its index, or None if there are 200 already.
    pub fn add_equipment(&mut self, owner: u8, kind: u8) -> Option<usize> {
        let index = (0..EQUIPMENT_COUNT).find(|&i| self.equipment(i).occupied == 0)?;
        let mut e = EquipmentSlot {
            index,
            name_id: 0,
            occupied: 1,
            flags: 0,
            owner,
            kind,
            equipped_by: UNEQUIPPED,
            damage_formula: 1,
            attack_power: 16,
            crit_bonus: 3,
            slots: 4,
            model: 0,
            abilities: [SLOT_EMPTY; 4],
        };
        e.rename();
        self.set_equipment(&e);
        Some(index)
    }

    /// Throws a piece away. What someone wears stays, since the game expects everyone to have a weapon.
    pub fn remove_equipment(&mut self, index: usize) -> bool {
        let mut e = self.equipment(index);
        if e.equipped_by != UNEQUIPPED {
            return false;
        }
        e.occupied = 0;
        self.set_equipment(&e);
        true
    }

    /// Its owner puts it on in place of what they wear (MsEquipSaveWeapon).
    pub fn equip(&mut self, index: usize) {
        let mut e = self.equipment(index);
        let mut m = self.party_member(e.owner as usize);
        let worn = if e.kind == 0 { &mut m.weapon_slot } else { &mut m.armor_slot };
        let old = std::mem::replace(worn, index as u8);
        if (old as usize) < EQUIPMENT_COUNT {
            let mut old = self.equipment(old as usize);
            old.equipped_by = UNEQUIPPED;
            self.set_equipment(&old);
        }
        e.equipped_by = e.owner;
        self.set_equipment(&e);
        self.set_party_member(&m);
    }
}

fn weapon_name(e: &EquipmentSlot) -> u16 {
    let has = |id: u16| e.abilities.contains(&id) as i32;
    let on = |id: u16| e.abilities.contains(&id);

    let mut atk = has(0x8062);
    atk += has(0x8063);
    atk += has(0x8064);
    atk += has(0x8065);
    let mut mag = has(0x8066);
    mag += has(0x8067);
    mag += has(0x8068);
    mag += has(0x8069);
    let mut elem = has(0x801E);
    elem += has(0x8022);
    elem += has(0x8026);
    elem += has(0x802A);
    let mut stat = has(0x802E);
    stat += has(0x8036);
    stat += has(0x803A);
    stat += has(0x803E);
    stat += has(0x8042);
    stat += has(0x8046);
    stat += has(0x804A);

    if e.flags & (1 << 2) != 0 {
        return 0x5000;
    }
    if e.flags & (1 << 3) != 0 {
        return 0x5001;
    }
    if on(0x807A) {
        return 0x5002;
    }
    if elem >= 4 {
        return 0x5003;
    }
    if on(0x8019) {
        return 0x5004;
    }
    if on(0x800F) && on(0x8013) && on(0x8011) {
        return 0x5005;
    }
    if on(0x800F) && on(0x8011) {
        return 0x5006;
    }
    if on(0x800E) && on(0x8012) {
        return 0x5007;
    }
    if on(0x800F) {
        return 0x5008;
    }
    if on(0x800E) {
        return 0x5009;
    }
    if on(0x8013) {
        return 0x500A;
    }
    if on(0x8012) {
        return 0x500B;
    }
    if on(0x8011) {
        return 0x500C;
    }
    if on(0x8010) {
        return 0x500D;
    }
    if on(0x800D) {
        return 0x500F;
    }
    if stat >= 4 {
        return 0x5010;
    }
    if atk >= 4 {
        return 0x5013;
    }
    if mag >= 4 {
        return 0x5014;
    }
    if mag >= 3 && on(0x8006) {
        return 0x5015;
    }
    if on(0x800C) {
        return 0x5016;
    }
    if on(0x801A) {
        return 0x5017;
    }
    if elem >= 3 {
        return 0x5018;
    }
    if stat >= 3 {
        return 0x5019;
    }
    if (on(0x8003) || on(0x8004)) && on(0x8005) {
        return 0x501A;
    }
    if on(0x8003) || on(0x8004) {
        return 0x501B;
    }
    if on(0x8005) {
        return 0x5020;
    }
    if on(0x8006) {
        return 0x5021;
    }
    if on(0x8007) {
        return 0x5022;
    }
    if on(0x8001) {
        return 0x5023;
    }
    if on(0x8002) {
        return 0x5024;
    }
    if on(0x802E) {
        return 0x5025;
    }
    if on(0x804A) {
        return 0x5026;
    }
    if on(0x8036) {
        return 0x5027;
    }
    if on(0x803A) {
        return 0x5028;
    }
    if on(0x803E) {
        return 0x5029;
    }
    if on(0x8042) {
        return 0x502A;
    }
    if on(0x8046) {
        return 0x502B;
    }
    if atk >= 3 {
        return 0x502C;
    }
    if mag >= 3 {
        return 0x502D;
    }
    if elem >= 2 {
        return 0x502E;
    }
    let mut stat = 0;
    if on(0x802E) || on(0x802F) {
        stat += 1;
    }
    if on(0x8036) || on(0x8037) {
        stat += 1;
    }
    if on(0x803A) || on(0x803B) {
        stat += 1;
    }
    if on(0x803E) || on(0x803F) {
        stat += 1;
    }
    if on(0x8042) || on(0x8043) {
        stat += 1;
    }
    if on(0x8046) || on(0x8047) {
        stat += 1;
    }
    if on(0x804A) || on(0x804B) {
        stat += 1;
    }
    if stat >= 2 {
        return 0x502F;
    }
    if on(0x802F) {
        return 0x5030;
    }
    if on(0x804B) {
        return 0x5031;
    }
    if on(0x8037) {
        return 0x5032;
    }
    if on(0x803B) {
        return 0x5033;
    }
    if on(0x803F) {
        return 0x5034;
    }
    if on(0x8043) {
        return 0x5035;
    }
    if on(0x8047) {
        return 0x5036;
    }
    if on(0x8000) {
        return 0x5037;
    }
    if on(0x801E) {
        return 0x5038;
    }
    if on(0x8022) {
        return 0x5039;
    }
    if on(0x8026) {
        return 0x503A;
    }
    if on(0x802A) {
        return 0x503B;
    }
    if on(0x807C) {
        return 0x501C;
    }
    if on(0x807D) {
        return 0x501D;
    }
    if on(0x807E) {
        return 0x501E;
    }
    if on(0x807F) {
        return 0x501F;
    }
    if e.slots >= 4 {
        return 0x503C;
    }
    if mag > 0 && atk > 0 {
        return 0x503D;
    }
    if e.slots >= 2 {
        return 0x503E;
    }
    if on(0x8068) || on(0x8069) {
        return 0x503F;
    }
    if on(0x8064) || on(0x8065) {
        return 0x5040;
    }
    if on(0x8067) {
        return 0x5041;
    }
    if on(0x8066) {
        return 0x5042;
    }
    if on(0x8063) {
        return 0x5043;
    }
    if on(0x8062) {
        return 0x5044;
    }
    if on(0x800B) {
        return 0x5045;
    }
    return 0x5046;
}

fn armour_name(e: &EquipmentSlot) -> u16 {
    let has = |id: u16| e.abilities.contains(&id) as i32;
    let on = |id: u16| e.abilities.contains(&id);

    let mut v_8008 = has(0x8008);
    v_8008 += has(0x8009);
    v_8008 += has(0x800A);
    let mut elem_eat = has(0x8021);
    elem_eat += has(0x8025);
    elem_eat += has(0x8029);
    elem_eat += has(0x802D);
    let mut elem_proof = has(0x8020);
    elem_proof += has(0x8024);
    elem_proof += has(0x8028);
    elem_proof += has(0x802C);
    let mut auto_buf = has(0x8054);
    auto_buf += has(0x8055);
    auto_buf += has(0x8057);
    auto_buf += has(0x8058);
    let mut stat_proof = has(0x8030);
    stat_proof += has(0x8034);
    stat_proof += has(0x8038);
    stat_proof += has(0x803C);
    stat_proof += has(0x8040);
    stat_proof += has(0x8044);
    stat_proof += has(0x8048);
    stat_proof += has(0x804C);
    stat_proof += has(0x804E);
    stat_proof += has(0x8050);
    stat_proof += has(0x8052);
    let mut def_up = has(0x806A);
    def_up += has(0x806B);
    def_up += has(0x806C);
    def_up += has(0x806D);
    let mut mdef_up = has(0x806E);
    mdef_up += has(0x806F);
    mdef_up += has(0x8070);
    mdef_up += has(0x8071);
    let mut hp_up = has(0x8072);
    hp_up += has(0x8073);
    hp_up += has(0x8074);
    hp_up += has(0x8075);
    let mut mp_up = has(0x8076);
    mp_up += has(0x8077);
    mp_up += has(0x8078);
    mp_up += has(0x8079);
    let mut sos_buf = has(0x805E);
    sos_buf += has(0x805F);
    sos_buf += has(0x8060);
    sos_buf += has(0x8061);
    let mut auto_buf2 = has(0x8059);
    auto_buf2 += has(0x805A);
    auto_buf2 += has(0x805B);
    auto_buf2 += has(0x805C);
    auto_buf2 += has(0x805D);

    if on(0x8017) && on(0x8018) {
        return 0x504A;
    }
    if on(0x8080) {
        return 0x509E;
    }
    if on(0x8017) {
        return 0x504B;
    }
    if on(0x8018) {
        return 0x504C;
    }
    if elem_eat >= 4 {
        return 0x504D;
    }
    if elem_proof >= 4 {
        return 0x504E;
    }
    if auto_buf >= 4 {
        return 0x504F;
    }
    if v_8008 >= 3 {
        return 0x5050;
    }
    if on(0x8008) && on(0x8009) {
        return 0x5051;
    }
    if stat_proof >= 4 {
        return 0x5052;
    }
    if def_up >= 4 {
        return 0x5053;
    }
    if mdef_up >= 4 {
        return 0x5054;
    }
    if hp_up >= 4 {
        return 0x5055;
    }
    if mp_up >= 4 {
        return 0x5056;
    }
    if on(0x8016) {
        return 0x5057;
    }
    if on(0x8015) {
        return 0x5058;
    }
    if on(0x801B) && on(0x801C) {
        return 0x5059;
    }
    let n = auto_buf + has(0x8056);
    if n >= 3 {
        return 0x505A;
    }
    if elem_eat >= 3 {
        return 0x505B;
    }
    if on(0x801B) {
        return 0x505C;
    }
    if on(0x801C) {
        return 0x505D;
    }
    if on(0x800A) {
        return 0x505E;
    }
    if on(0x8009) {
        return 0x505F;
    }
    if sos_buf >= 4 {
        return 0x5060;
    }
    if sos_buf + auto_buf2 >= 4 {
        return 0x5061;
    }
    if stat_proof >= 3 {
        return 0x5062;
    }
    if on(0x801D) {
        return 0x5063;
    }
    if on(0x8008) {
        return 0x5064;
    }
    if elem_proof >= 3 {
        return 0x5065;
    }
    if sos_buf + auto_buf2 >= 3 {
        return 0x5066;
    }
    let n = auto_buf + has(0x8056);
    if n >= 2 {
        return 0x5067;
    }
    if sos_buf + auto_buf2 >= 2 {
        return 0x5068;
    }
    if on(0x8057) || on(0x805C) {
        return 0x5069;
    }
    if on(0x8056) || on(0x805B) {
        return 0x506A;
    }
    if on(0x8058) || on(0x805D) {
        return 0x506B;
    }
    if on(0x8054) || on(0x8059) {
        return 0x506C;
    }
    if on(0x8055) || on(0x805A) {
        return 0x506D;
    }
    if on(0x8007) {
        return 0x506E;
    }
    if def_up >= 3 {
        return 0x506F;
    }
    if mdef_up >= 3 {
        return 0x5070;
    }
    if hp_up >= 3 {
        return 0x5071;
    }
    if mp_up >= 3 {
        return 0x5072;
    }
    let mut n = 0;
    if on(0x8021) || on(0x8020) {
        n += 1;
    }
    if on(0x8025) || on(0x8024) {
        n += 1;
    }
    if on(0x8029) || on(0x8028) {
        n += 1;
    }
    if on(0x802D) || on(0x802C) {
        n += 1;
    }
    if n >= 2 {
        return 0x5073;
    }
    if stat_proof >= 2 {
        return 0x5074;
    }
    if on(0x8021) {
        return 0x5075;
    }
    if on(0x8025) {
        return 0x5076;
    }
    if on(0x8029) {
        return 0x5077;
    }
    if on(0x802D) {
        return 0x5078;
    }
    if on(0x8052) || on(0x8053) {
        return 0x5079;
    }
    if on(0x804E) || on(0x804F) {
        return 0x507A;
    }
    if on(0x8050) || on(0x8051) {
        return 0x507B;
    }
    if on(0x804C) || on(0x804D) {
        return 0x507C;
    }
    if on(0x8030) || on(0x8031) {
        return 0x507D;
    }
    if on(0x8034) || on(0x8035) {
        return 0x507E;
    }
    if on(0x8038) || on(0x8039) {
        return 0x507F;
    }
    if on(0x803C) || on(0x803D) {
        return 0x5080;
    }
    if on(0x8040) || on(0x8041) {
        return 0x5081;
    }
    if on(0x8044) || on(0x8045) {
        return 0x5082;
    }
    if on(0x8048) || on(0x8049) {
        return 0x5083;
    }
    if on(0x8020) || on(0x801F) {
        return 0x5084;
    }
    if on(0x8024) || on(0x8023) {
        return 0x5085;
    }
    if on(0x8028) || on(0x8027) {
        return 0x5086;
    }
    if on(0x802C) || on(0x802B) {
        return 0x5087;
    }
    if on(0x805E) {
        return 0x5088;
    }
    if on(0x8061) {
        return 0x5089;
    }
    if on(0x8060) {
        return 0x508A;
    }
    if on(0x805F) {
        return 0x508B;
    }
    if hp_up + mp_up >= 4 {
        return 0x508C;
    }
    if e.slots >= 4 {
        return 0x508D;
    }
    if def_up > 0 && mdef_up > 0 {
        return 0x508E;
    }
    if def_up >= 2 {
        return 0x508F;
    }
    if mdef_up >= 2 {
        return 0x5090;
    }
    if hp_up >= 2 {
        return 0x5091;
    }
    if mp_up >= 2 {
        return 0x5092;
    }
    if on(0x806C) || on(0x806D) {
        return 0x5093;
    }
    if on(0x8070) || on(0x8071) {
        return 0x5094;
    }
    if on(0x8078) || on(0x8079) {
        return 0x5095;
    }
    if on(0x8074) || on(0x8075) {
        return 0x5096;
    }
    if e.slots >= 3 {
        return 0x5097;
    }
    if on(0x806A) || on(0x806B) {
        return 0x5098;
    }
    if on(0x806E) || on(0x806F) {
        return 0x5099;
    }
    if on(0x8076) || on(0x8077) {
        return 0x509A;
    }
    if on(0x8072) || on(0x8073) {
        return 0x509B;
    }
    if e.slots >= 2 {
        return 0x509C;
    }
    return 0x509D;
}

#[cfg(test)]
mod tests {
    use super::super::SAVE_FILE_SIZE;
    use super::*;

    #[test]
    fn names_follow_the_abilities() {
        let mut save = FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap();
        let i = save.add_equipment(0, 0).unwrap();
        let mut e = save.equipment(i);
        assert_eq!((e.name_id, e.title()), (0x503C, GEAR_NAMES[0x3C][0].1));
        e.abilities = [0x801E, 0x8022, 0x8026, 0x802A]; // the four elements
        e.rename();
        assert_eq!(e.name_id, 0x5003);
        e.flags = 1 << 2;
        e.rename();
        assert_eq!((e.name_id, e.title()), (0x5000, "Caladbolg"));
        e.kind = 1;
        e.abilities = [0x8017, 0x8018, SLOT_EMPTY, SLOT_EMPTY];
        e.rename();
        assert_eq!(e.name_id, 0x504A);
    }

    #[test]
    fn new_equipment_can_be_worn_and_thrown_away() {
        let mut save = FfxSave::from_bytes(&vec![0u8; SAVE_FILE_SIZE]).unwrap();
        let first = save.add_equipment(5, 1).unwrap();
        let second = save.add_equipment(5, 1).unwrap();
        save.equip(first);
        save.equip(second);
        assert_eq!(save.party_member(5).armor_slot as usize, second);
        assert_eq!(save.equipment(first).equipped_by, UNEQUIPPED);
        assert!(save.remove_equipment(first) && !save.remove_equipment(second));
        assert_eq!(save.add_equipment(0, 0), Some(first));
    }
}
