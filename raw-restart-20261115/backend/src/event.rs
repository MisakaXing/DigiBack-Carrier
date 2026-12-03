//! Byte-wise event decoding avoids alignment casts and flexible-array padding.
use crate::abi;
use anyhow::{ensure, Result};
use serde::{Deserialize, Serialize};
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct BusState {
    pub node_id: u32,
    pub local_node_id: u32,
    pub bm_node_id: u32,
    pub irm_node_id: u32,
    pub root_node_id: u32,
    pub generation: u32,
}
impl From<abi::BusReset> for BusState {
    fn from(v: abi::BusReset) -> Self {
        Self {
            node_id: v.node_id,
            local_node_id: v.local_node_id,
            bm_node_id: v.bm_node_id,
            irm_node_id: v.irm_node_id,
            root_node_id: v.root_node_id,
            generation: v.generation,
        }
    }
}
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct IsoHeader {
    pub bytes: [u8; 8],
    /// Raw extra header bytes copied by OHCI into the completion event. The
    /// prefix up to data_length is payload; any excess is not wire payload.
    #[serde(default)]
    pub extra_bytes: Vec<u8>,
    pub data_length: u16,
    pub tag: u8,
    pub channel: u8,
    pub tcode: u8,
    pub sy: u8,
    pub timestamp_raw: u32,
    pub cycle_seconds: u8,
    pub cycle_count: u16,
}
impl IsoHeader {
    pub fn parse(bytes: [u8; 8]) -> Self {
        let q = u32::from_be_bytes(bytes[..4].try_into().unwrap());
        let timestamp_raw = u32::from_be_bytes(bytes[4..].try_into().unwrap());
        Self {
            bytes,
            extra_bytes: Vec::new(),
            data_length: (q >> 16) as u16,
            tag: ((q >> 14) & 3) as u8,
            channel: ((q >> 8) & 63) as u8,
            tcode: ((q >> 4) & 15) as u8,
            sy: (q & 15) as u8,
            timestamp_raw,
            cycle_seconds: ((timestamp_raw >> 13) & 7) as u8,
            cycle_count: (timestamp_raw & 8191) as u16,
        }
    }
    pub fn parse_record(bytes: &[u8], header_size: u32) -> Result<Self> {
        abi::validate_receive_header_size(header_size)?;
        ensure!(
            bytes.len() == header_size as usize,
            "ISO header record has wrong size"
        );
        let mut header = Self::parse(bytes[..8].try_into().unwrap());
        header.extra_bytes = bytes[8..].to_vec();
        Ok(header)
    }
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Request2 {
    pub closure: u64,
    pub tcode: u32,
    pub offset: u64,
    pub source_node_id: u32,
    pub destination_node_id: u32,
    pub card: u32,
    pub generation: u32,
    pub handle: u32,
    pub length: u32,
    pub data: Vec<u8>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub enum Event {
    Request2(Request2),
    BusReset {
        closure: u64,
        state: BusState,
    },
    Response {
        closure: u64,
        rcode: u32,
        data: Vec<u8>,
    },
    IsoInterrupt {
        closure: u64,
        cycle: u32,
        headers: Vec<IsoHeader>,
    },
    Resource {
        closure: u64,
        event_type: u32,
        handle: u32,
        channel: i32,
        bandwidth: i32,
    },
    Unknown {
        closure: u64,
        event_type: u32,
    },
}
fn n32(b: &[u8], at: usize) -> Result<u32> {
    ensure!(at + 4 <= b.len(), "short event u32 at {at}");
    Ok(u32::from_ne_bytes(b[at..at + 4].try_into().unwrap()))
}
fn n64(b: &[u8], at: usize) -> Result<u64> {
    ensure!(at + 8 <= b.len(), "short event u64 at {at}");
    Ok(u64::from_ne_bytes(b[at..at + 8].try_into().unwrap()))
}
pub fn parse(bytes: &[u8]) -> Result<Event> {
    parse_with_iso_header_size(bytes, 8)
}
/// The completion record stride is the context's configured header_size, not
/// always eight. Extra payload quadlets remain in their original wire order.
pub fn parse_with_iso_header_size(bytes: &[u8], header_size: u32) -> Result<Event> {
    abi::validate_receive_header_size(header_size)?;
    let closure = n64(bytes, 0)?;
    let t = n32(bytes, 8)?;
    Ok(match t {
        abi::EVENT_BUS_RESET => Event::BusReset {
            closure,
            state: BusState {
                node_id: n32(bytes, 12)?,
                local_node_id: n32(bytes, 16)?,
                bm_node_id: n32(bytes, 20)?,
                irm_node_id: n32(bytes, 24)?,
                root_node_id: n32(bytes, 28)?,
                generation: n32(bytes, 32)?,
            },
        },
        abi::EVENT_RESPONSE => {
            let rcode = n32(bytes, 12)?;
            let length = n32(bytes, 16)? as usize;
            ensure!(
                length <= bytes.len().saturating_sub(abi::RESPONSE_DATA_OFFSET),
                "response payload truncated: declared {length}, read {}",
                bytes.len()
            );
            Event::Response {
                closure,
                rcode,
                data: bytes[20..20 + length].to_vec(),
            }
        }
        abi::EVENT_REQUEST2 => {
            let tcode = n32(bytes, 12)?;
            let length = n32(bytes, 44)?;
            let carries_data = tcode == 0 || tcode == 1 || (0x11..=0x17).contains(&tcode);
            let data = if carries_data {
                ensure!(
                    (length as usize) <= bytes.len().saturating_sub(abi::REQUEST2_DATA_OFFSET),
                    "REQUEST2 payload truncated"
                );
                bytes[abi::REQUEST2_DATA_OFFSET..abi::REQUEST2_DATA_OFFSET + length as usize]
                    .to_vec()
            } else {
                Vec::new()
            };
            Event::Request2(Request2 {
                closure,
                tcode,
                offset: n64(bytes, 16)?,
                source_node_id: n32(bytes, 24)?,
                destination_node_id: n32(bytes, 28)?,
                card: n32(bytes, 32)?,
                generation: n32(bytes, 36)?,
                handle: n32(bytes, 40)?,
                length,
                data,
            })
        }
        abi::EVENT_ISO_INTERRUPT => {
            let cycle = n32(bytes, 12)?;
            let length = n32(bytes, 16)? as usize;
            ensure!(
                length % header_size as usize == 0,
                "ISO completion length {length} is not a multiple of context header_size {header_size}"
            );
            ensure!(
                length <= bytes.len().saturating_sub(abi::ISO_HEADER_OFFSET),
                "ISO headers truncated"
            );
            let headers = bytes[20..20 + length]
                .chunks_exact(header_size as usize)
                .map(|h| IsoHeader::parse_record(h, header_size))
                .collect::<Result<Vec<_>>>()?;
            Event::IsoInterrupt {
                closure,
                cycle,
                headers,
            }
        }
        abi::EVENT_ISO_RESOURCE_ALLOCATED | abi::EVENT_ISO_RESOURCE_DEALLOCATED => {
            Event::Resource {
                closure,
                event_type: t,
                handle: n32(bytes, 12)?,
                channel: n32(bytes, 16)? as i32,
                bandwidth: n32(bytes, 20)? as i32,
            }
        }
        _ => Event::Unknown {
            closure,
            event_type: t,
        },
    })
}
/// Validate one response. A mismatched closure must never satisfy a later request.
pub fn response(event: Event, expected_closure: u64, expected_len: usize) -> Result<Vec<u8>> {
    match event {
        Event::Response {
            closure,
            rcode,
            data,
        } => {
            ensure!(
                closure == expected_closure,
                "response closure mismatch {closure:#x} != {expected_closure:#x}"
            );
            ensure!(rcode == 0, "FireWire response rcode={rcode:#x}");
            ensure!(
                data.len() == expected_len,
                "response length {} != {expected_len}",
                data.len()
            );
            Ok(data)
        }
        other => anyhow::bail!("expected response, got {other:?}"),
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    fn base(t: u32) -> Vec<u8> {
        let mut b = 17u64.to_ne_bytes().to_vec();
        b.extend(t.to_ne_bytes());
        b
    }
    fn request_prefix(tcode: u32, length: u32) -> Vec<u8> {
        let mut b = base(6);
        b.extend(tcode.to_ne_bytes());
        b.extend(0xffff_f0df_0000u64.to_ne_bytes());
        for word in [0xffc1, 0xffc0, 2, 9, 11, length] {
            b.extend(word.to_ne_bytes());
        }
        b
    }
    #[test]
    fn request2_full_size_data_starts_at_48_and_exceeds_64k_event() {
        let data: Vec<u8> = (0..65532).map(|i| (i % 251) as u8).collect();
        let mut bytes = request_prefix(1, data.len() as u32);
        assert_eq!(bytes.len(), 48);
        bytes.extend(&data);
        assert_eq!(bytes.len(), 65580);
        if let Event::Request2(request) = parse(&bytes).unwrap() {
            assert_eq!(request.offset, 0xffff_f0df_0000);
            assert_eq!(
                (
                    request.source_node_id,
                    request.destination_node_id,
                    request.card,
                    request.generation,
                    request.handle
                ),
                (0xffc1, 0xffc0, 2, 9, 11)
            );
            assert_eq!(request.data, data);
        } else {
            panic!()
        }
        bytes.pop();
        assert!(parse(&bytes).is_err());
    }
    #[test]
    fn read_request_has_requested_length_but_no_incoming_payload() {
        let bytes = request_prefix(5, 4096);
        if let Event::Request2(request) = parse(&bytes).unwrap() {
            assert_eq!(request.length, 4096);
            assert!(request.data.is_empty());
        } else {
            panic!()
        }
    }
    #[test]
    fn response_flexible_array_starts_at_20_not_sizeof_24() {
        let mut b = base(1);
        b.extend(0u32.to_ne_bytes());
        b.extend(4u32.to_ne_bytes());
        b.extend([0x12, 0x34, 0x56, 0x78]);
        assert_eq!(
            response(parse(&b).unwrap(), 17, 4).unwrap(),
            [0x12, 0x34, 0x56, 0x78]
        );
        b.pop();
        assert!(parse(&b).is_err());
    }
    #[test]
    fn response_rejects_closure_rcode_length() {
        for (c, r, l) in [(18, 0, 4), (17, 0x13, 4), (17, 0, 3)] {
            assert!(response(
                Event::Response {
                    closure: c,
                    rcode: r,
                    data: vec![0; l]
                },
                17,
                4
            )
            .is_err());
        }
    }
    #[test]
    fn header8_big_endian_and_native_event_fields() {
        let mut b = base(3);
        b.extend(99u32.to_ne_bytes());
        b.extend(8u32.to_ne_bytes());
        b.extend(0x2000_63a5u32.to_be_bytes());
        b.extend(0x0000_b123u32.to_be_bytes());
        if let Event::IsoInterrupt { headers, .. } = parse(&b).unwrap() {
            let h = &headers[0];
            assert_eq!(
                (h.data_length, h.tag, h.channel, h.tcode, h.sy),
                (8192, 1, 35, 10, 5)
            );
            assert_eq!((h.cycle_seconds, h.cycle_count), (5, 0x1123));
        } else {
            panic!()
        }
        b[16..20].copy_from_slice(&7u32.to_ne_bytes());
        assert!(parse(&b).is_err());
    }
    #[test]
    fn variable_iso_record_stride_preserves_raw_extra_payload_in_wire_order() {
        for size in [16u32, 248] {
            let mut event = base(3);
            event.extend(99u32.to_ne_bytes());
            event.extend((size * 2).to_ne_bytes());
            for sequence in [0x40000001u32, 0x40000002] {
                let mut record = 0x100063a5u32.to_be_bytes().to_vec();
                record.extend(0x0000b123u32.to_be_bytes());
                record.extend(sequence.to_be_bytes());
                record.resize(size as usize, 0x79);
                event.extend(record);
            }
            if let Event::IsoInterrupt { headers, .. } =
                parse_with_iso_header_size(&event, size).unwrap()
            {
                assert_eq!(headers.len(), 2);
                assert_eq!(headers[0].extra_bytes.len(), size as usize - 8);
                assert_eq!(
                    u32::from_be_bytes(headers[0].extra_bytes[..4].try_into().unwrap()),
                    0x40000001
                );
                assert_eq!(
                    u32::from_be_bytes(headers[1].extra_bytes[..4].try_into().unwrap()),
                    0x40000002
                );
            } else {
                panic!()
            }
            event[16..20].copy_from_slice(&(size * 2 - 4).to_ne_bytes());
            assert!(parse_with_iso_header_size(&event, size).is_err());
        }
        for size in [0, 4, 7, 15, 249, 256] {
            assert!(parse_with_iso_header_size(&[], size).is_err());
        }
    }
    #[test]
    fn bus_reset_exact_36_bytes() {
        let mut b = base(0);
        for x in 1u32..=6 {
            b.extend(x.to_ne_bytes());
        }
        assert_eq!(b.len(), 36);
        if let Event::BusReset { state, .. } = parse(&b).unwrap() {
            assert_eq!(state.generation, 6)
        } else {
            panic!()
        }
    }
    #[test]
    fn allocation_event_type_is_4_and_failure_channel_is_signed() {
        let mut b = base(4);
        b.extend(1u32.to_ne_bytes());
        b.extend((-1i32).to_ne_bytes());
        b.extend(0u32.to_ne_bytes());
        if let Event::Resource { channel, .. } = parse(&b).unwrap() {
            assert_eq!(channel, -1)
        } else {
            panic!()
        }
    }
}
