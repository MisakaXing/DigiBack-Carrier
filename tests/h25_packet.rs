//! Native H25 framing differs from BB01: type + BE24 sequence per payload.
use phaseone::{capture::Frame, transport::{Packet, PacketMeta}};

fn packet(payload: Vec<u8>, slot: u32) -> Packet {
    Packet { meta: PacketMeta { length: payload.len() as u32, slot, generation: 45,
        ..Default::default() }, payload }
}
fn image(sequence: u32, body: &[u8], slot: u32) -> Packet {
    let mut bytes = (0x4000_0000 | sequence).to_be_bytes().to_vec();
    bytes.extend_from_slice(body);
    packet(bytes, slot)
}

#[test]
fn header_is_type_then_be24_and_non_image_does_not_consume_sequence() {
    let mut frame = Frame::with_header(6, 8, 45, 4).unwrap();
    assert!(!frame.push(&packet(vec![0x80, 0, 0, 1, 0, 0, 0, 0], 0)).unwrap());
    assert!(!frame.push(&image(1, &[0x12, 0x34, 0x56, 0x78], 1)).unwrap());
    assert!(frame.push(&image(2, &[0x9a, 0xbc], 2)).unwrap());
    assert_eq!(frame.sensor_le().unwrap(), [0x34, 0x12, 0x78, 0x56, 0xbc, 0x9a]);
    assert_eq!((frame.image_packets, frame.packets), (2, 3));
}

#[test]
fn missing_duplicate_or_zero_sequence_cannot_complete_raw() {
    for sequence in [0, 2, 0x010000] {
        let mut frame = Frame::with_header(8, 8, 45, 4).unwrap();
        assert!(frame.push(&image(sequence, &[1; 4], 0)).is_err());
        assert!(frame.sensor_le().is_err());
    }
    let mut frame = Frame::with_header(8, 8, 45, 4).unwrap();
    assert!(!frame.push(&image(1, &[1; 4], 0)).unwrap());
    assert!(frame.push(&image(1, &[1; 4], 1)).is_err());
    assert!(frame.sensor_le().is_err());
}

#[test]
fn bus_reset_or_truncated_private_header_never_enters_raw() {
    let mut frame = Frame::with_header(8, 8, 45, 4).unwrap();
    let mut reset = image(1, &[1; 4], 0);
    reset.meta.generation = 46;
    assert!(frame.push(&reset).is_err());
    assert!(frame.push(&packet(vec![0x40, 0], 0)).is_err());
    assert!(frame.sensor_le().is_err());
}

#[test]
fn native_full_geometry_ends_at_seq_11089_with_short_payload_2692() {
    const EXPECTED: usize = 4134 * 5488 * 2;
    let mut frame = Frame::with_header(EXPECTED, 4096, 45, 4).unwrap();
    let body = vec![0x12; 4092];
    for sequence in 1..=11088 {
        assert!(!frame.push(&image(sequence, &body, sequence - 1)).unwrap());
    }
    let last = image(11089, &[0x34; 2688], 11088);
    assert_eq!(last.payload.len(), 2692);
    assert!(frame.push(&last).unwrap());
    let raw = frame.sensor_le().unwrap();
    assert_eq!(raw.len(), EXPECTED);
    assert_eq!(&raw[EXPECTED - 2..], &[0x34, 0x34]);
    assert!(frame.trailing().is_empty());
    assert_eq!(frame.image_packets, 11089);
}

#[test]
fn full_geometry_with_1024_byte_packets_preserves_the_raw_and_padded_tail() {
    const SENSOR_BYTES: usize = 4134 * 5488 * 2;
    let mut frame = Frame::with_header(SENSOR_BYTES, 1024, 45, 4).unwrap();
    let body = [0x12; 1020];
    for sequence in 1..=44485 {
        assert!(!frame.push(&image(sequence, &body, sequence - 1)).unwrap());
    }
    let mut final_body = [0xa2; 1020];
    final_body[..84].fill(0x34);
    assert!(frame.push(&image(44486, &final_body, 44485)).unwrap());
    let raw = frame.sensor_le().unwrap();
    assert_eq!(raw.len(), SENSOR_BYTES);
    assert_eq!(&raw[SENSOR_BYTES - 86..SENSOR_BYTES - 84], &[0x12, 0x12]);
    assert_eq!(&raw[SENSOR_BYTES - 84..], &[0x34; 84]);
    assert_eq!(frame.trailing(), &[0xa2; 936]);
}

#[test]
fn short_middle_packet_is_rejected_and_padded_final_is_trimmed() {
    let mut frame = Frame::with_header(6, 8, 45, 4).unwrap();
    assert!(frame.push(&image(1, &[0x12, 0x34], 0)).is_err());
    assert!(frame.sensor_le().is_err());
    let mut frame = Frame::with_header(6, 8, 45, 4).unwrap();
    assert!(!frame.push(&image(1, &[1, 2, 3, 4], 0)).unwrap());
    assert!(frame.push(&image(2, &[5, 6, 0xaa, 0xbb], 1)).unwrap());
    assert_eq!(frame.sensor_le().unwrap(), [2, 1, 4, 3, 6, 5]);
    assert_eq!(frame.trailing(), [0xaa, 0xbb]);
}
