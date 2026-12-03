use phaseone::{
    capture::Frame,
    device::Device,
    registry,
    rom::{crc16, Register, Rom},
    transport::{Packet, PacketMeta},
};

fn words() -> Vec<u32> {
    include!("../fixtures/bb010542-rom.rs")
        .chunks_exact(4)
        .map(|x| u32::from_be_bytes(x.try_into().unwrap()))
        .collect()
}
fn fix_block(w: &mut [u32], at: usize) {
    let n = (w[at] >> 16) as usize;
    w[at] = (w[at] & 0xffff0000) | u32::from(crc16(&w[at + 1..at + 1 + n]));
}
fn fix_bus(w: &mut [u32]) {
    let n = ((w[0] >> 16) & 255) as usize;
    w[0] = (w[0] & 0xffff0000) | u32::from(crc16(&w[1..=n]));
}
#[test]
fn actual_rom_full_crc_guid_serial_and_csrs() {
    let r = Rom::from_words(words()).unwrap();
    assert_eq!(r.guid, "00e0580000420a1e");
    assert_eq!(r.serial.as_deref(), Some("BB010542"));
    assert_eq!(r.crc_length, 31);
    assert_eq!(r.units[0].csr_bases["ISCSR"], 0xfffff0015f00);
    assert_eq!(r.units[0].model_id, Some(66));
    assert_eq!(r.root.entries.len(), 5);
}
#[test]
fn rejects_truncated_bus_crc_coverage() {
    let mut w = words();
    w.truncate(5);
    assert!(Rom::from_words(w)
        .unwrap_err()
        .to_string()
        .contains("CRC coverage"));
}
#[test]
fn rejects_wire_little_endian_and_unaligned() {
    let w = words();
    let le: Vec<_> = w.into_iter().flat_map(u32::to_le_bytes).collect();
    assert!(Rom::from_wire(&le).is_err());
    assert!(Rom::from_wire(&[1, 2, 3]).is_err());
}
#[test]
fn rejects_bad_bus_crc() {
    let mut w = words();
    w[4] ^= 1;
    assert!(Rom::from_words(w)
        .unwrap_err()
        .to_string()
        .contains("bus ROM CRC"));
}
#[test]
fn validates_leaf_and_directory_crcs_independently() {
    for index in [5, 11, 14, 21] {
        let mut w = words();
        w[index] ^= 1;
        fix_bus(&mut w);
        assert!(Rom::from_words(w)
            .unwrap_err()
            .to_string()
            .contains("CRC mismatch"));
    }
}
#[test]
fn rejects_out_of_range_signed_pointer() {
    let mut w = words();
    w[10] = 0xd1800000;
    fix_block(&mut w, 5);
    fix_bus(&mut w);
    assert!(Rom::from_words(w)
        .unwrap_err()
        .to_string()
        .contains("relative pointer"));
}
#[test]
fn rejects_directory_cycle() {
    let mut w = words();
    w[10] = 0xd1fffffb;
    fix_block(&mut w, 5);
    fix_bus(&mut w);
    assert!(Rom::from_words(w)
        .unwrap_err()
        .to_string()
        .contains("cycle"));
}
#[test]
fn nested_fe_csr_has_precedence_and_text_is_preserved() {
    let mut w = words();
    w[31] = 0xfe000001;
    // directory at32, three entries, followed by a standard textual leaf.
    w.extend([
        0x00030000, 0x78006000, 0x44007000, 0x81000001, 0x00030000, 0, 0, 0x46570000,
    ]);
    fix_block(&mut w, 36);
    fix_block(&mut w, 32);
    fix_block(&mut w, 21);
    fix_bus(&mut w);
    let r = Rom::from_words(w).unwrap();
    assert_eq!(r.units[0].csr_bases["TSCSR"], 0xfffff0018000);
    assert_eq!(r.units[0].csr_bases["EMCSR"], 0xfffff001c000);
    assert!(r.identity_texts.contains(&"FW".to_owned()));
}
#[test]
fn recognized_is_not_supported_and_unknown_is_readonly() {
    let r = Rom::from_words(words()).unwrap();
    let d = Device::identify("fixture", r, 0).unwrap();
    assert!(d.recognized);
    assert!(!d.supported);
    assert!(d.iso_values.is_empty());
    assert_eq!(d.factory_iso_values, [50, 100]);
    assert_eq!(registry::lookup(2097264).unwrap().name, "Credo 40");
    assert!(registry::lookup(0x99999).is_none());
    assert!(registry::lookup(0xffffff).is_none());
}
#[test]
fn register_preserves_high_bits_and_rejects_overflow() {
    let r = Register::decode(0x7839012c).unwrap();
    assert_eq!((r.csr, r.offset, r.start, r.width), (0x39, 0x12c, 0, 16));
    assert_eq!(r.replace(0xabcd0000, 1).unwrap(), 0xabcd0001);
    assert!(r.replace(0, 0x10000).is_err());
    let full = Register::decode(0xf8380008).unwrap();
    assert_eq!(full.replace(0, 0xffffffff).unwrap(), 0xffffffff);
    assert!(Register::decode(0xffff0001).is_err());
}
fn packet(data: &[u8], slot: u32, generation: u32) -> Packet {
    Packet {
        meta: PacketMeta {
            length: data.len() as u32,
            slot,
            generation,
            ..Default::default()
        },
        payload: data.to_vec(),
    }
}
#[test]
fn frame_preserves_first_fefe_and_terminal_short_packet() {
    let mut f = Frame::new(6, 4, 7).unwrap();
    assert!(!f.push(&packet(&[0xfe, 0xfe, 0x14, 0x18], 0, 7)).unwrap());
    assert!(f.push(&packet(&[0x17, 0xdc], 1, 7)).unwrap());
    assert_eq!(f.sensor_le().unwrap(), [0xfe, 0xfe, 0x18, 0x14, 0xdc, 0x17]);
}
#[test]
fn frame_keeps_real_tail_and_accepts_zero_pixel_packets() {
    let mut f = Frame::new(6, 4, 7).unwrap();
    assert!(!f.push(&packet(&[0; 4], 0, 7)).unwrap());
    assert!(f.push(&packet(&[0, 0, 0x12, 0x34], 1, 7)).unwrap());
    assert_eq!(f.trailing(), [0x12, 0x34]);
    assert_eq!(f.sensor_le().unwrap(), [0; 6]);
}
#[test]
fn empty_bus_packets_are_not_pixels() {
    let mut f = Frame::new(4, 4, 7).unwrap();
    assert!(!f.push(&packet(&[], 0, 7)).unwrap());
    assert!(f.push(&packet(&[0; 4], 1, 7)).unwrap());
    assert_eq!(f.packets, 2);
}
#[test]
fn partial_reset_and_slot_corruption_never_produces_raw() {
    let mut f = Frame::new(12, 4, 7).unwrap();
    assert!(f.push(&packet(&[0; 2], 0, 7)).is_err());
    assert!(f.sensor_le().is_err());
    assert!(f.push(&packet(&[0; 4], 0, 8)).is_err());
    assert!(f.push(&packet(&[0; 4], 1, 7)).is_err());
    let mut p = packet(&[0; 4], 0, 7);
    p.meta.length = 3;
    assert!(f.push(&p).is_err());
}
