//! Linux firewire-cdev ABI 5, checked against the freshly downloaded board UAPI:
//! raw-restart-20261115/evidence/board-headers/headers/linux/firewire-cdev.h.
//! ioctl encoding here is Linux asm-generic (aarch64/x86_64), never Darwin's.
use std::mem::size_of;
pub const CLIENT_VERSION: u32 = 5;
pub const EVENT_BUS_RESET: u32 = 0;
pub const EVENT_RESPONSE: u32 = 1;
pub const EVENT_ISO_INTERRUPT: u32 = 3;
pub const EVENT_ISO_RESOURCE_ALLOCATED: u32 = 4;
pub const EVENT_ISO_RESOURCE_DEALLOCATED: u32 = 5;
pub const EVENT_REQUEST2: u32 = 6;
pub const EVENT_ISO_INTERRUPT_MULTICHANNEL: u32 = 9;
pub const MC_ISO_CLOSURE: u64 = 0x4d43_4953_4f42_4631;
pub const REQUEST2_DATA_OFFSET: usize = 48;
pub const ASYNC_REGION_CLOSURE: u64 = 0x4153_594e_4352_4731;
pub const RESPONSE_DATA_OFFSET: usize = 20;
pub const ISO_HEADER_OFFSET: usize = 20;
pub const BUS_RESET_WIRE_SIZE: usize = 36;
pub const RESET_CLOSURE: u64 = 0x5253_5445_504f_4348;
pub const ISO_CLOSURE: u64 = 0x4953_4f48_4452_3038;
pub const IRM_CLOSURE: u64 = 0x4952_4d4f_4e43_4531;
pub const IRM_FREE_CLOSURE: u64 = 0x4952_4d46_5245_4531;
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct GetInfo {
    pub version: u32,
    pub rom_length: u32,
    pub rom: u64,
    pub bus_reset: u64,
    pub bus_reset_closure: u64,
    pub card: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct BusReset {
    pub closure: u64,
    pub event_type: u32,
    pub node_id: u32,
    pub local_node_id: u32,
    pub bm_node_id: u32,
    pub irm_node_id: u32,
    pub root_node_id: u32,
    pub generation: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct SendRequest {
    pub tcode: u32,
    pub length: u32,
    pub offset: u64,
    pub closure: u64,
    pub data: u64,
    pub generation: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct Allocate {
    pub offset: u64,
    pub closure: u64,
    pub length: u32,
    pub handle: u32,
    pub region_end: u64,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct SendResponse {
    pub rcode: u32,
    pub length: u32,
    pub data: u64,
    pub handle: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct Request2Prefix {
    pub closure: u64,
    pub event_type: u32,
    pub tcode: u32,
    pub offset: u64,
    pub source_node_id: u32,
    pub destination_node_id: u32,
    pub card: u32,
    pub generation: u32,
    pub handle: u32,
    pub length: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct CreateIsoContext {
    pub context_type: u32,
    pub header_size: u32,
    pub channel: u32,
    pub speed: u32,
    pub closure: u64,
    pub handle: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct SetIsoChannels {
    pub channels: u64,
    pub handle: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct IsoMcInterrupt {
    pub closure: u64,
    pub event_type: u32,
    pub completed: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct QueueIso {
    pub packets: u64,
    pub data: u64,
    pub size: u32,
    pub handle: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct StartIso {
    pub cycle: i32,
    pub sync: u32,
    pub tags: u32,
    pub handle: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct Handle {
    pub handle: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct IsoResource {
    pub closure: u64,
    pub channels: u64,
    pub bandwidth: u32,
    pub handle: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct ResponsePrefix {
    pub closure: u64,
    pub event_type: u32,
    pub rcode: u32,
    pub length: u32,
}
#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct IsoPrefix {
    pub closure: u64,
    pub event_type: u32,
    pub cycle: u32,
    pub header_length: u32,
}
pub const fn ioc(direction: u64, nr: u64, size: usize) -> u64 {
    (direction << 30) | ((size as u64) << 16) | (0x23 << 8) | nr
}
pub const GET_INFO: u64 = ioc(3, 0, size_of::<GetInfo>());
pub const SEND_REQUEST: u64 = ioc(1, 1, size_of::<SendRequest>());
pub const ALLOCATE: u64 = ioc(3, 2, size_of::<Allocate>());
pub const DEALLOCATE: u64 = ioc(1, 3, size_of::<Handle>());
pub const SEND_RESPONSE: u64 = ioc(1, 4, size_of::<SendResponse>());
pub const CREATE_ISO_CONTEXT: u64 = ioc(3, 8, size_of::<CreateIsoContext>());
pub const QUEUE_ISO: u64 = ioc(3, 9, size_of::<QueueIso>());
pub const START_ISO: u64 = ioc(1, 10, size_of::<StartIso>());
pub const STOP_ISO: u64 = ioc(1, 11, size_of::<Handle>());
pub const ALLOCATE_ISO_RESOURCE: u64 = ioc(3, 13, size_of::<IsoResource>());
pub const DEALLOCATE_ISO_RESOURCE: u64 = ioc(1, 14, size_of::<Handle>());
pub const GET_SPEED: u64 = ioc(0, 17, 0);
pub const ALLOCATE_ISO_RESOURCE_ONCE: u64 = ioc(1, 15, size_of::<IsoResource>());
pub const DEALLOCATE_ISO_RESOURCE_ONCE: u64 = ioc(1, 16, size_of::<IsoResource>());
pub const FLUSH_ISO: u64 = ioc(1, 24, size_of::<Handle>());
pub const SET_ISO_CHANNELS: u64 = ioc(1, 23, size_of::<SetIsoChannels>());
/// Type2 chunk capacity includes LE header, payload, pad and LE trailer.
/// It is unrelated to PPB HEADER_LENGTH and never sets that field.
pub fn mc_receive_control(chunk_bytes: usize) -> anyhow::Result<u32> {
    anyhow::ensure!(
        chunk_bytes > 0 && chunk_bytes <= 65532 && chunk_bytes % 4 == 0,
        "MC chunk must be 4..65532 bytes and quadlet aligned"
    );
    Ok((1 << 16) | chunk_bytes as u32)
}
pub fn receive_control(payload: u32, interrupt: bool) -> anyhow::Result<u32> {
    receive_control_with_header_size(payload, interrupt, 8)
}
pub fn validate_receive_header_size(header_size: u32) -> anyhow::Result<()> {
    anyhow::ensure!(
        header_size >= 8 && header_size <= 252 && header_size % 4 == 0,
        "receive header size must be quadlet aligned in 8..252 (8-bit queue field)"
    );
    Ok(())
}
/// Single PPB packet. payload is streaming DMA capacity/stride, NOT the wire
/// length minus any coherent/event prefix. The receive descriptor itself is 4B.
pub fn receive_control_with_header_size(
    payload: u32,
    interrupt: bool,
    header_size: u32,
) -> anyhow::Result<u32> {
    validate_receive_header_size(header_size)?;
    anyhow::ensure!(
        payload > 0 && payload <= 65535 && payload % 4 == 0,
        "PPB payload must be quadlet aligned and 1..65535 bytes"
    );
    Ok((header_size << 24) | ((interrupt as u32) << 16) | payload)
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn abi_64bit_layout_and_ioctl_values() {
        assert_eq!(size_of::<GetInfo>(), 40);
        assert_eq!(size_of::<SendRequest>(), 40);
        assert_eq!(size_of::<Allocate>(), 32);
        assert_eq!(size_of::<SendResponse>(), 24);
        assert_eq!(size_of::<Request2Prefix>(), 48);
        assert_eq!(
            std::mem::offset_of!(Request2Prefix, length) + 4,
            REQUEST2_DATA_OFFSET
        );
        assert_eq!(ALLOCATE, 0xc0202302);
        assert_eq!(DEALLOCATE, 0x40042303);
        assert_eq!(SEND_RESPONSE, 0x40182304);
        assert_eq!(size_of::<CreateIsoContext>(), 32);
        assert_eq!(size_of::<QueueIso>(), 24);
        assert_eq!(size_of::<BusReset>(), 40);
        assert_eq!(size_of::<IsoResource>(), 24);
        assert_eq!(size_of::<ResponsePrefix>(), 24);
        assert_eq!(size_of::<IsoPrefix>(), 24);
        assert_eq!(
            std::mem::offset_of!(ResponsePrefix, length) + 4,
            RESPONSE_DATA_OFFSET
        );
        assert_eq!(
            std::mem::offset_of!(IsoPrefix, header_length) + 4,
            ISO_HEADER_OFFSET
        );
        assert_eq!(
            std::mem::offset_of!(BusReset, generation) + 4,
            BUS_RESET_WIRE_SIZE
        );
        assert_eq!(GET_INFO, 0xc0282300);
        assert_eq!(SEND_REQUEST, 0x40282301);
        assert_eq!(CREATE_ISO_CONTEXT, 0xc0202308);
        assert_eq!(QUEUE_ISO, 0xc0182309);
        assert_eq!(START_ISO, 0x4010230a);
        assert_eq!(STOP_ISO, 0x4004230b);
        assert_eq!(ALLOCATE_ISO_RESOURCE, 0xc018230d);
        assert_eq!(DEALLOCATE_ISO_RESOURCE, 0x4004230e);
        assert_eq!(GET_SPEED, 0x2311);
        assert_eq!(ALLOCATE_ISO_RESOURCE_ONCE, 0x4018230f);
        assert_eq!(DEALLOCATE_ISO_RESOURCE_ONCE, 0x40182310);
        assert_eq!(FLUSH_ISO, 0x40042318);
        assert_eq!(size_of::<SetIsoChannels>(), 16);
        assert_eq!(size_of::<IsoMcInterrupt>(), 16);
        assert_eq!(std::mem::offset_of!(IsoMcInterrupt, completed), 12);
        assert_eq!(SET_ISO_CHANNELS, 0x40102317);
    }
    #[test]
    fn ppb_descriptor_is_one_header8_packet() {
        assert_eq!(receive_control(8192, true).unwrap(), 0x08012000);
        assert!(receive_control(65536, false).is_err());
        assert!(receive_control(3, false).is_err());
    }
    #[test]
    fn mc_descriptor_capacity_is_full_record_storage_without_ppb_header_field() {
        assert_eq!(mc_receive_control(4104).unwrap(), 0x00011008);
        assert_eq!(mc_receive_control(65532).unwrap(), 0x0001fffc);
        for size in [0,1,4103,65535,65536] { assert!(mc_receive_control(size).is_err()); }
    }
    #[test]
    fn ppb_header_size_must_fit_single_queue_field_without_touching_payload() {
        assert_eq!(
            receive_control_with_header_size(4096, true, 16).unwrap(),
            0x10011000
        );
        assert_eq!(
            receive_control_with_header_size(4096, true, 248).unwrap(),
            0xf8011000
        );
        assert!(receive_control_with_header_size(4096, true, 256).is_err());
        assert!(receive_control_with_header_size(4096, true, 249).is_err());
    }
}
