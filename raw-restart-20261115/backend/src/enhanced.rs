//! Capture One 9.0.1 Enhanced protocol, separate from Legacy packet framing.
//!
//! These register operations are independently testable and not wired to the
//! hardware capture CLI until frame framing/IIB parsing and cancellation close.
//! Evidence: docs/C1_FIREWIRE_V3_WB_AND_ENHANCED_20261117.md and rea-enhanced-v4.
use crate::connection::{self, RegisterIo};
use anyhow::{bail, ensure, Result};
use serde::Serialize;
use std::{collections::BTreeMap,time::Duration};

pub const TRANSFER_COMMAND: u32 = 0xf8040004;
pub const TRANSFER_STATUS: u32 = 0xf8040008;
pub const NOTIFICATIONS: u32 = 0xf804000c;
pub const IMAGE_INFO_LENGTH: u32 = 0xf8040010;
pub const LAST_FRAME: u32 = 0xf8040018;
pub const STOP_END_OF_STREAM: u32 = 0xf8040020;
pub const IMAGE_INFO_COMMAND: u16 = 0x2820;

#[derive(Debug, Clone, Copy, Serialize)]
pub struct Capabilities { pub primary: u32, pub secondary: u32 }
impl Capabilities {
    pub fn require_enhanced(self) -> Result<()> {
        ensure!(self.secondary & (1<<8)!=0, "CS48 bit8 Enhanced mode is absent");
        ensure!(self.primary & (1<<23)!=0, "CS44 bit23 streaming protocol is absent");
        Ok(())
    }
    pub fn storage(self)->bool { self.secondary & (1<<2)!=0 }
    pub fn host_present(self)->bool { self.secondary & (1<<3)!=0 }
    pub fn hardware_wb(self)->bool { self.secondary & ((1<<8)|(1<<5))==((1<<8)|(1<<5)) }
}

/// 10222160 fallback is legal only with TS+CS groups and CS48 bit7.
/// Keys use the same group|0x40 convention as the descriptor codec.
pub fn resolve_group4(bases:&BTreeMap<u8,u64>,caps:Capabilities)->Result<u64> {
    caps.require_enhanced()?;
    let base=if let Some(&explicit)=bases.get(&0x44) {explicit} else {
        ensure!(caps.secondary&(1<<7)!=0 && bases.contains_key(&0x7a),"Enhanced CSR absent and native fallback unavailable");
        bases.get(&0x78).ok_or_else(||anyhow::anyhow!("TS CSR absent"))?
            .checked_add(0x100).ok_or_else(||anyhow::anyhow!("Enhanced CSR overflow"))?
    };
    ensure!(base<1u64<<48 && base%4==0,"invalid Enhanced CSR base");
    Ok(base)
}

/// 10243820 initializes +0xd4=1, +0xd8=0x400. Cached key0x65 may replace +0xd4.
#[derive(Debug, Clone, Copy, Serialize)]
pub struct ConnectOptions { pub cached_setting_65: Option<u32> }
impl Default for ConnectOptions { fn default()->Self {Self{cached_setting_65:None}} }

/// A partial connection receipt also permits cleanup after an uncertain write.
#[derive(Debug, Default, Clone, Serialize)]
pub struct ConnectionReceipt { pub host_present_attempted: bool, pub prefix_configured: bool }

pub fn connect_prefix(io:&mut impl RegisterIo,caps:Capabilities,options:ConnectOptions,
                      receipt:&mut ConnectionReceipt)->Result<()> {
    caps.require_enhanced()?;
    ensure!(!receipt.host_present_attempted && !receipt.prefix_configured,"connection already attempted");
    if caps.storage() { ensure!(connection::storage_mode(io)?!=1,"camera configured for CompactFlash storage"); }
    if caps.host_present() {
        receipt.host_present_attempted=true;
        io.write_register(0x38380024,2)?;
    }
    if caps.storage() { wait_storage(io,true)?; }
    // 10231f80: bit17+bit8 means the original does not write this older setting.
    if caps.secondary & (1<<17)==0 {
        io.write_register(0xf8040024,options.cached_setting_65.unwrap_or(1))?;
    }
    io.write_register(0xf8040000,0x400)?;
    receipt.prefix_configured=true;
    Ok(())
}

fn wait_storage(io:&mut impl RegisterIo,connecting:bool)->Result<()> {
    let started=io.elapsed();
    loop {
        let value=connection::storage_mode(io)?;
        if if connecting {matches!(value,0|0x80)} else {value!=0x80} { return Ok(()); }
        ensure!(io.elapsed().saturating_sub(started)<Duration::from_secs(5),"Enhanced storage transition timed out");
        io.sleep(Duration::from_millis(100));
    }
}

/// Only the host-present tail, not a substitute for stopping workers/transfers.
pub fn disconnect_prefix(io:&mut impl RegisterIo,caps:Capabilities,receipt:&mut ConnectionReceipt)->Result<()> {
    if receipt.host_present_attempted {
        io.write_register(0x38380024,0)?;
        io.sleep(Duration::from_millis(200));
        if caps.storage() {wait_storage(io,false)?;}
    }
    *receipt=ConnectionReceipt::default();
    Ok(())
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub enum TransferPhase { Code00, Code10, Code20, Complete30 }
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub struct TransferStatus {
    pub raw: u32, pub phase: TransferPhase, pub pending: u8, pub image_info_ready: bool,
}
impl TransferStatus {
    /// 10232090; preserve unclassified high byte, do not invent phase semantics.
    pub fn decode(raw:u32)->Result<Self> {
        let phase=match raw&0xff {0=>TransferPhase::Code00,0x10=>TransferPhase::Code10,
            0x20=>TransferPhase::Code20,0x30=>TransferPhase::Complete30,
            other=>bail!("invalid Enhanced transfer phase {other:#x}")};
        let ready=match (raw>>8)&0xff {0=>false,0x10=>true,other=>bail!("invalid Enhanced IIB status {other:#x}")};
        Ok(Self{raw,phase,pending:(raw>>16) as u8,image_info_ready:ready})
    }
}

pub fn read_status(io:&mut impl RegisterIo,caps:Capabilities)->Result<TransferStatus> {
    caps.require_enhanced()?;
    TransferStatus::decode(io.read_register(TRANSFER_STATUS)?)
}

/// Normal still capture has the agent's live-preview-active byte clear.
/// Its shutter control is +0x30; availability of live preview does not select it.
pub fn set_normal_shutter(io:&mut impl RegisterIo,caps:Capabilities,enabled:bool)->Result<()> {
    caps.require_enhanced()?;
    io.write_register(0xf8040030,u32::from(enabled))
}

/// Live-preview-active path uses the original cached control word, preserving
/// bit0 and all other settings. Caller must supply that cache, not a guess/read.
pub fn set_live_preview_shutter(io:&mut impl RegisterIo,caps:Capabilities,cached_control:u32,enabled:bool)->Result<u32> {
    caps.require_enhanced()?;
    ensure!(caps.secondary&(1<<10)!=0,"Live Preview is not supported");
    let control=if enabled {cached_control|2} else {cached_control & !2};
    io.write_register(0xf8040050,control)?;
    Ok(control)
}

/// Must follow successful host RX SetupAndStart. No Legacy 0x81 command here.
pub fn begin_transfer_after_host_ready(io:&mut impl RegisterIo,caps:Capabilities)->Result<()> {
    caps.require_enhanced()?;
    io.write_register(0xf8040014,0x44c)?;
    read_status(io,caps)?;
    io.write_register(TRANSFER_COMMAND,0x10)?;
    read_status(io,caps)?;
    Ok(())
}

fn wait_status(io:&mut impl RegisterIo,caps:Capabilities,need_info:bool,
               cancelled:impl Fn()->bool)->Result<TransferStatus> {
    let started=io.elapsed();
    loop {
        ensure!(!cancelled(),"Enhanced status wait cancelled");
        let s=read_status(io,caps)?;
        if s.phase==TransferPhase::Complete30 && (!need_info||s.image_info_ready) {return Ok(s);}
        ensure!(io.elapsed().saturating_sub(started)<Duration::from_secs(10),"Enhanced status wait timed out");
        io.sleep(Duration::from_millis(10));
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub struct LastFrame { pub reported: u32, pub bounded: u32, pub corrected_out_of_range: bool }
pub fn wait_transfer_done(io:&mut impl RegisterIo,caps:Capabilities,frame_capacity:u32,
                          cancelled:impl Fn()->bool)->Result<LastFrame> {
    ensure!(frame_capacity>0,"zero Enhanced frame capacity");
    wait_status(io,caps,false,cancelled)?;
    let reported=io.read_register(LAST_FRAME)?;
    // 10248020 clamps a camera last-frame number beyond the allocated capacity.
    Ok(LastFrame{reported,bounded:reported.min(frame_capacity),corrected_out_of_range:reported>frame_capacity})
}

/// Original conditional EOS stop; caller must establish the transport condition.
pub fn stop_end_of_stream(io:&mut impl RegisterIo,caps:Capabilities,transport_present:bool)->Result<()> {
    caps.require_enhanced()?;
    io.sleep(Duration::from_millis(10));
    if transport_present {io.write_register(STOP_END_OF_STREAM,1)?;}
    io.sleep(Duration::from_millis(10));
    Ok(())
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub struct ImageInfoRequest { pub dla_command: u16, pub reported_bytes: u32 }
pub fn image_info_request(io:&mut impl RegisterIo,caps:Capabilities,max_bytes:u32,
                          cancelled:impl Fn()->bool)->Result<ImageInfoRequest> {
    wait_status(io,caps,true,cancelled)?;
    let length=io.read_register(IMAGE_INFO_LENGTH)?;
    ensure!(length<=max_bytes,"image-info block exceeds local allocation bound");
    Ok(ImageInfoRequest{dla_command:IMAGE_INFO_COMMAND,reported_bytes:length})
}

/// Preserve bytes, never reinterpret a metadata block as a RAW image.
pub fn validate_image_info_payload(request:ImageInfoRequest,payload:&[u8])->Result<()> {
    ensure!(request.dla_command==IMAGE_INFO_COMMAND,"wrong ImageInfoBlock command");
    ensure!(payload.len()==request.reported_bytes as usize,"incomplete ImageInfoBlock payload");
    Ok(())
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct ImageInfoTag {
    pub id:u16, pub declared_element_size:u16, pub effective_element_size:u32, pub bytes:u32,
    /// Original bytes; no guessed type conversion, compression mode or WB meaning.
    pub big_endian_value:Vec<u8>, pub inline:bool,
}
impl ImageInfoTag {
    /// Original swaps each 2/4/8-byte element, leaving byte elements unchanged.
    pub fn little_endian_elements(&self)->Result<Vec<u8>> {
        ensure!(matches!(self.effective_element_size,1|2|4|8),"unsupported ImageInfoBlock element width");
        let mut bytes=self.big_endian_value.clone();
        for value in bytes.chunks_exact_mut(self.effective_element_size as usize) {value.reverse();}
        Ok(bytes)
    }
}
/// 10235070: BE version/count, 12-byte entries (id,element-size,byte-size,inline-or-offset).
/// Local policy rejects malformed offsets instead of the native log-and-skip.
pub fn parse_image_info(payload:&[u8])->Result<Vec<ImageInfoTag>> {
    ensure!(payload.len()>=4,"short ImageInfoBlock header");
    let u16_at=|p:usize|u16::from_be_bytes(payload[p..p+2].try_into().unwrap());
    let u32_at=|p:usize|u32::from_be_bytes(payload[p..p+4].try_into().unwrap());
    ensure!(u16_at(0)==1,"unsupported ImageInfoBlock version");
    let count=u16_at(2) as usize;
    let directory_end=4+count*12;
    ensure!(directory_end<=payload.len(),"short ImageInfoBlock directory");
    let mut tags=Vec::with_capacity(count);
    for n in 0..count {
        let p=4+n*12;let id=u16_at(p);let declared_element_size=u16_at(p+2);let bytes=u32_at(p+4);
        if bytes==0 {continue;}
        let effective_element_size=if declared_element_size==0 {bytes} else {u32::from(declared_element_size)};
        ensure!(bytes%effective_element_size==0,"ImageInfoBlock size is not a multiple of element size");
        let inline=bytes<=4;
        let offset=if inline {p+8} else {u32_at(p+8) as usize};
        if !inline {ensure!(offset>=directory_end,"ImageInfoBlock value overlaps directory");}
        let end=offset.checked_add(bytes as usize).ok_or_else(||anyhow::anyhow!("ImageInfoBlock offset overflow"))?;
        ensure!(end<=payload.len(),"ImageInfoBlock value exceeds payload");
        ensure!(!tags.iter().any(|t:&ImageInfoTag|t.id==id),"duplicate ImageInfoBlock tag {id:#x}");
        tags.push(ImageInfoTag{id,declared_element_size,effective_element_size,bytes,big_endian_value:payload[offset..end].to_vec(),inline});
    }
    Ok(tags)
}

#[derive(Debug, Serialize)]
pub struct TaggedTransfer {
    /// Deframed wire bytes, including last-frame padding. Not labelled sensor RAW.
    pub bytes:Vec<u8>, pub frames:u32, pub duplicate_frames:u32, pub ignored_frames:u32,
}
/// Independent Enhanced implementation of 10267690's tagged streaming branch.
/// Wire byte0=0x40, bytes1..3=BE24 one-based sequence. Does not use frame.rs.
pub fn assemble_tagged_transfer(packets:&[Vec<u8>],packet_bytes:usize,last_frame:u32)->Result<TaggedTransfer> {
    ensure!(packet_bytes>4 && packet_bytes<=65535 && packet_bytes%4==0,"invalid Enhanced packet allocation");
    ensure!(last_frame>0 && last_frame<=0x00ffffff,"invalid Enhanced last-frame number");
    let content=packet_bytes-4;
    let length=content.checked_mul(last_frame as usize).ok_or_else(||anyhow::anyhow!("Enhanced transfer size overflow"))?;
    ensure!(length<=512*1024*1024,"Enhanced transfer exceeds local memory bound");
    let mut output=vec![0;length];let mut seen=vec![false;last_frame as usize];
    let mut duplicates=0;let mut ignored=0;
    for packet in packets {
        ensure!(packet.len()==packet_bytes,"short/oversized Enhanced packet");
        let sequence=u32::from_be_bytes([0,packet[1],packet[2],packet[3]]);
        if packet[0]!=0x40 || sequence==0 || sequence>last_frame {ignored+=1;continue;}
        let index=(sequence-1) as usize;let at=index*content;
        if seen[index] {
            ensure!(output[at..at+content]==packet[4..],"conflicting duplicate Enhanced frame {sequence}");
            duplicates+=1;
        } else {output[at..at+content].copy_from_slice(&packet[4..]);seen[index]=true;}
    }
    ensure!(seen.iter().all(|v|*v),"missing Enhanced frames; retransmission required");
    Ok(TaggedTransfer{bytes:output,frames:last_frame,duplicate_frames:duplicates,ignored_frames:ignored})
}

/// 102311c0 uses group4 only after checking mode5/6/7; does not force a mode.
pub fn write_hardware_white_balance(io:&mut impl RegisterIo,caps:Capabilities,rgb:[f32;3])->Result<()> {
    caps.require_enhanced()?;
    ensure!(caps.hardware_wb(),"Enhanced hardware WB not advertised");
    ensure!(rgb.iter().all(|v|!v.is_infinite()),"infinite WB gain is rejected");
    let mode=io.read_register(0xf8040100)?;
    ensure!(matches!(mode,5..=7),"Enhanced hardware WB mode must be5/6/7, observed {mode}");
    for (descriptor,value) in [0xf8040104,0xf8040108,0xf804010c].into_iter().zip(rgb) {
        if !value.is_nan()&&value>f32::EPSILON {io.write_register(descriptor,value.to_bits())?;}
    }
    Ok(())
}

/// Enforced boundary until the real Enhanced stream framing is implemented.
pub fn decode_sensor_frame(_payload:&[u8])->Result<Vec<u16>> {
    bail!("Enhanced framing/compression/ImageInfoBlock binding are not closed; refusing Legacy wire-header fallback")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::VecDeque;
    #[derive(Debug,PartialEq)] enum Op {R(u32),W(u32,u32),Sleep(u64)}
    struct Mock {reads:VecDeque<(u32,u32)>,trace:Vec<Op>,now:Duration,fail_write:Option<u32>}
    impl Mock {fn new(reads:Vec<(u32,u32)>)->Self{Self{reads:reads.into(),trace:vec![],now:Duration::ZERO,fail_write:None}}}
    impl RegisterIo for Mock {
        fn read_register(&mut self,r:u32)->Result<u32>{self.trace.push(Op::R(r));let(a,v)=self.reads.pop_front().expect("unexpected read");assert_eq!(a,r);Ok(v)}
        fn write_register(&mut self,r:u32,v:u32)->Result<()>{self.trace.push(Op::W(r,v));ensure!(self.fail_write!=Some(r),"injected write failure");Ok(())}
        fn elapsed(&self)->Duration{self.now}
        fn sleep(&mut self,d:Duration){self.trace.push(Op::Sleep(d.as_millis() as u64));self.now+=d;}
    }
    fn caps(extra:u32)->Capabilities {Capabilities{primary:1<<23,secondary:(1<<8)|extra}}
    #[test] fn connect_uses_two_and_original_constructor_defaults(){
        let mut io=Mock::new(vec![(0xf83a0080,0x81),(0xf83a0080,0x81),(0xf83a0080,0x80)]);
        let mut r=ConnectionReceipt::default();connect_prefix(&mut io,caps(12),ConnectOptions::default(),&mut r).unwrap();
        assert_eq!(io.trace,vec![Op::R(0xf83a0080),Op::W(0x38380024,2),Op::R(0xf83a0080),Op::Sleep(100),Op::R(0xf83a0080),Op::W(0xf8040024,1),Op::W(0xf8040000,0x400)]);assert!(r.prefix_configured);
    }
    #[test] fn format_capability_skips_old_setting_and_cache_is_explicit(){
        let mut io=Mock::new(vec![]);connect_prefix(&mut io,caps(1<<17),ConnectOptions{cached_setting_65:Some(4)},&mut ConnectionReceipt::default()).unwrap();
        assert_eq!(io.trace,vec![Op::W(0xf8040000,0x400)]);
        let mut io=Mock::new(vec![]);connect_prefix(&mut io,caps(0),ConnectOptions{cached_setting_65:Some(4)},&mut ConnectionReceipt::default()).unwrap();
        assert_eq!(io.trace,vec![Op::W(0xf8040024,4),Op::W(0xf8040000,0x400)]);
    }
    #[test] fn cf_or_missing_capabilities_do_not_write(){
        let mut io=Mock::new(vec![(0xf83a0080,1)]);assert!(connect_prefix(&mut io,caps(12),ConnectOptions::default(),&mut ConnectionReceipt::default()).is_err());assert_eq!(io.trace,vec![Op::R(0xf83a0080)]);
        for c in [Capabilities{primary:0,secondary:1<<8},Capabilities{primary:1<<23,secondary:0}] {
            let mut io=Mock::new(vec![]);assert!(connect_prefix(&mut io,c,ConnectOptions::default(),&mut ConnectionReceipt::default()).is_err());assert!(io.trace.is_empty());
        }
    }
    #[test] fn uncertain_host_present_write_can_be_cleaned_up(){
        let mut io=Mock::new(vec![]);io.fail_write=Some(0x38380024);let mut r=ConnectionReceipt::default();
        assert!(connect_prefix(&mut io,caps(8),ConnectOptions::default(),&mut r).is_err());assert!(r.host_present_attempted);
        io.fail_write=None;disconnect_prefix(&mut io,caps(8),&mut r).unwrap();
        assert_eq!(io.trace,vec![Op::W(0x38380024,2),Op::W(0x38380024,0),Op::Sleep(200)]);
    }
    #[test] fn status_validates_distinct_fields_without_guessing_phases(){
        let s=TransferStatus::decode(0xaa031030).unwrap();assert_eq!(s.phase,TransferPhase::Complete30);assert_eq!(s.pending,3);assert!(s.image_info_ready);assert_eq!(s.raw,0xaa031030);
        for invalid in [0x31,0x0130,0x2030]{assert!(TransferStatus::decode(invalid).is_err());}
    }
    #[test] fn begin_uses_enhanced_command_not_81(){
        let mut io=Mock::new(vec![(TRANSFER_STATUS,0),(TRANSFER_STATUS,0x10)]);begin_transfer_after_host_ready(&mut io,caps(0)).unwrap();
        assert_eq!(io.trace,vec![Op::W(0xf8040014,0x44c),Op::R(TRANSFER_STATUS),Op::W(TRANSFER_COMMAND,0x10),Op::R(TRANSFER_STATUS)]);
    }
    #[test] fn completion_and_iib_require_separate_status_and_length(){
        let mut io=Mock::new(vec![(TRANSFER_STATUS,0x20),(TRANSFER_STATUS,0x30),(LAST_FRAME,8),(TRANSFER_STATUS,0x30),(TRANSFER_STATUS,0x1030),(IMAGE_INFO_LENGTH,12)]);
        assert_eq!(wait_transfer_done(&mut io,caps(0),7,||false).unwrap(),LastFrame{reported:8,bounded:7,corrected_out_of_range:true});
        let r=image_info_request(&mut io,caps(0),32,||false).unwrap();assert_eq!(r,ImageInfoRequest{dla_command:0x2820,reported_bytes:12});
        assert!(validate_image_info_payload(r,&[0;12]).is_ok());assert!(validate_image_info_payload(r,&[0;11]).is_err());
        assert_eq!(io.trace.iter().filter(|v|**v==Op::Sleep(10)).count(),2);
    }
    #[test] fn cancellation_has_no_extra_status_io(){
        let mut io=Mock::new(vec![]);assert!(wait_transfer_done(&mut io,caps(0),4,||true).is_err());assert!(io.trace.is_empty());
    }
    #[test] fn wb_uses_own_group_and_validates_mode_before_writes(){
        let mut io=Mock::new(vec![(0xf8040100,5)]);write_hardware_white_balance(&mut io,caps(1<<5),[2.,1.,3.]).unwrap();
        assert_eq!(io.trace,vec![Op::R(0xf8040100),Op::W(0xf8040104,2f32.to_bits()),Op::W(0xf8040108,1f32.to_bits()),Op::W(0xf804010c,3f32.to_bits())]);
        let mut io=Mock::new(vec![(0xf8040100,4)]);assert!(write_hardware_white_balance(&mut io,caps(1<<5),[2.,1.,3.]).is_err());assert_eq!(io.trace,vec![Op::R(0xf8040100)]);
    }
    #[test] fn unknown_stream_cannot_be_decoded_as_legacy(){assert!(decode_sensor_frame(&[0x81,0,0,0]).is_err());}
    #[test] fn group4_fallback_requires_all_native_prerequisites(){
        let mut bases:BTreeMap<u8,u64>=[(0x78,0xfffff0001000),(0x7a,0xfffff0003000)].into_iter().collect();
        assert!(resolve_group4(&bases,caps(0)).is_err());assert_eq!(resolve_group4(&bases,caps(1<<7)).unwrap(),0xfffff0001100);
        bases.insert(0x44,0xfffff0009000);assert_eq!(resolve_group4(&bases,caps(0)).unwrap(),0xfffff0009000);
    }
    #[test] fn shutter_route_depends_on_active_preview_not_only_support(){
        let mut io=Mock::new(vec![]);set_normal_shutter(&mut io,caps(1<<10),true).unwrap();
        assert_eq!(set_live_preview_shutter(&mut io,caps(1<<10),0x81,true).unwrap(),0x83);
        assert_eq!(io.trace,vec![Op::W(0xf8040030,1),Op::W(0xf8040050,0x83)]);
        assert!(set_live_preview_shutter(&mut io,caps(0),0,false).is_err());
    }
    #[test] fn status_timeout_and_iib_bound_are_enforced(){
        let mut io=Mock::new(vec![(TRANSFER_STATUS,0x20);1001]);assert!(wait_transfer_done(&mut io,caps(0),1,||false).is_err());assert_eq!(io.now,Duration::from_secs(10));
        let mut io=Mock::new(vec![(TRANSFER_STATUS,0x1030),(IMAGE_INFO_LENGTH,u32::MAX)]);
        assert!(image_info_request(&mut io,caps(0),1024,||false).is_err());
    }
    #[test] fn image_info_inline_and_offset_bytes_follow_native_directory(){
        let b=[0,1,0,2, 1,4,0,4,0,0,0,4,0,0,0,50,
            2,1,0,1,0,0,0,5,0,0,0,28, b'a',b'b',b'c',b'd',0];
        let t=parse_image_info(&b).unwrap();assert_eq!(t.len(),2);
        assert_eq!((t[0].id,t[0].declared_element_size,t[0].inline),(0x104,4,true));assert_eq!(t[0].big_endian_value,[0,0,0,50]);assert_eq!(t[0].little_endian_elements().unwrap(),[50,0,0,0]);
        assert_eq!(t[1].big_endian_value,b"abcd\0");assert!(!t[1].inline);
        let mut bad=b;bad[27]=12;assert!(parse_image_info(&bad).is_err());
        assert!(parse_image_info(&b[..27]).is_err());
    }
    #[test] fn tagged_frames_reorder_and_reject_missing_or_conflicting_data(){
        let first=vec![0x40,0,0,1,0x12,0x34,0x56,0x78];let second=vec![0x40,0,0,2,0xab,0xcd,0xef,0];
        let result=assemble_tagged_transfer(&[second.clone(),first.clone(),first.clone()],8,2).unwrap();
        assert_eq!(result.bytes,[0x12,0x34,0x56,0x78,0xab,0xcd,0xef,0]);assert_eq!(result.duplicate_frames,1);
        assert!(assemble_tagged_transfer(&[second.clone()],8,2).is_err());
        let mut conflict=first.clone();conflict[7]=0;
        assert!(assemble_tagged_transfer(&[first,second,conflict],8,2).is_err());
    }
}
