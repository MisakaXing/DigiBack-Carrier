use anyhow::{bail, Result};
use phaseone::{device::{self, Device}, rom::crc16, transport::{Packet,Transport}};
use std::collections::BTreeMap;

const CS:u64=0xfffff0016200;
const IS:u64=0xfffff0015f00;
const TS:u64=0xfffff0015e00;
const FCSR:u64=0xfffff0016400;
struct Back {
    model:u32, generation:u32, words:BTreeMap<u64,u32>,
    reads:Vec<u64>, writes:Vec<(u64,u32)>, fail_caps:bool,
}
impl Back {
    fn new(model:u32, cap44:u32,cap48:u32)->Self {
        Self{model,generation:7,words:BTreeMap::from([(CS+0x44,cap44),(CS+0x48,cap48),
            (CS+0x30,50),(CS+0x78,(1<<9)|(1<<12)),(IS+0x12c,0xabcd0000),
            (IS+0x14c,0xface0032),(TS+8,0)]),reads:Vec::new(),writes:Vec::new(),fail_caps:false}
    }
}
impl Transport for Back {
    fn rom(&mut self)->Result<Vec<u32>> {
        let mut w:Vec<_>=include!("../fixtures/bb010542-rom.rs").chunks_exact(4)
            .map(|b|u32::from_be_bytes(b.try_into().unwrap())).collect();
        w[23]=0x13000000|self.model;
        let n=(w[21]>>16) as usize;w[21]=(w[21]&0xffff0000)|u32::from(crc16(&w[22..22+n]));
        let n=((w[0]>>16)&255) as usize;w[0]=(w[0]&0xffff0000)|u32::from(crc16(&w[1..=n]));
        Ok(w)
    }
    fn generation(&self)->u32{self.generation}
    fn read(&mut self,address:u64)->Result<u32>{
        self.reads.push(address);
        if address==IS+0x2b4{bail!("write-only query context must never be read")}
        if self.fail_caps&&address==CS+0x44{bail!("injected unavailable capability CSR")}
        Ok(*self.words.get(&address).unwrap_or(&0))
    }
    fn write(&mut self,address:u64,value:u32)->Result<()>{self.writes.push((address,value));self.words.insert(address,value);Ok(())}
    fn rx_start(&mut self,_:u32,_:u32,_:u32)->Result<u32>{bail!("no capture allowed in feature test")}
    fn rx_next(&mut self,_:usize,_:u32)->Result<Option<Packet>>{bail!("no capture allowed")}
    fn rx_stop(&mut self)->Result<()>{bail!("no capture allowed")}
}

#[test]
fn back_info_reads_native_versions_and_counter_only_when_requested() {
    let mut back = Back::new(0x50, 1 << 17, 1 << 9);
    back.words.extend([(CS + 0x40, 0x01128000), (CS + 0x3c, 0x01012003),
        (FCSR, 0x01018000), (CS + 0x60, 24873), (FCSR + 0x1000, 0x02008000),
        (FCSR + 0x2000, 0x01012018), (FCSR + 0x3000, 0x01002004), (CS + 0x84, 0x02108000)]);
    let mut device = Device::discover(&mut back, "mock").unwrap();
    assert!(device.back_info.is_none());
    assert!(!back.reads.contains(&(CS + 0x40)));
    let start = back.reads.len();
    device.read_back_info(&mut back);
    assert_eq!(&back.reads[start..], &[CS + 0x60, CS + 0x40, CS + 0x3c, FCSR,
        FCSR + 0x1000, FCSR + 0x2000, FCSR + 0x3000, CS + 0x84]);
    let serialized = serde_json::to_value(&device).unwrap();
    assert_eq!(serialized["back_info"]["firmware_version"], "1.1.2");
    assert_eq!(serialized["back_info"]["fpga_version"], "1.0.1");
    assert_eq!(serialized["back_info"]["boot_version"], "1.0.1d3");
    assert_eq!(serialized["back_info"]["cpld_version"], "2.0");
    assert_eq!(serialized["back_info"]["pavr_version"], "1.0.1d24");
    assert_eq!(serialized["back_info"]["uifc_version"], "1.0d4");
    assert_eq!(serialized["back_info"]["tgen_version"], "2.1");
    assert_eq!(serialized["back_info"]["lifetime_captures"], 24873);
    assert!(back.writes.is_empty());
}

#[test]
fn back_info_handles_extended_versions_unavailable_registers_and_generation_change() {
    let mut back = Back::new(0x72, 1 << 14, 0);
    back.words.extend([(CS + 0x40, 0x0304000b), (FCSR, u32::MAX)]);
    let mut device = Device::discover(&mut back, "mock").unwrap();
    device.read_back_info(&mut back);
    let info = device.back_info.as_ref().unwrap();
    assert_eq!(info.firmware_version.as_deref(), Some("3.04.11"));
    assert!(info.fpga_version.is_none());
    assert_eq!(info.lifetime_captures, Some(0));

    back.generation += 1;
    let start = back.reads.len();
    device.read_back_info(&mut back);
    assert!(device.back_info.is_none());
    assert_eq!(back.reads.len(), start);
}

#[test]
fn h25_iso_retains_explicit_software_plan_without_enabling_unverified_geometry() {
    let mut back=Back::new(0x50,1<<17,0);
    let d=Device::discover(&mut back,"mock").unwrap();
    assert!(d.recognized);assert!(!d.supported);assert_eq!(d.iso_values,vec![50,100,200,400]);
    assert!(back.writes.is_empty());
    assert_eq!(device::set_iso(&mut back,&d,100).unwrap(),0xabcd0001);
    assert_eq!(back.writes,vec![(IS+0x12c,0xabcd0001)]);
    assert_eq!(device::set_iso(&mut back,&d,400).unwrap(),0xabcd0001);
    assert_eq!(d.capture_software_gain(400).unwrap(),4);
}

#[test]
fn iq_direct_iso_uses_bitmap_and_preserves_high_bits() {
    let mut back=Back::new(0x72,1<<14,1<<8);
    let d=Device::discover(&mut back,"mock").unwrap();
    assert!(!d.supported);assert_eq!(d.iso_values,vec![50,100]);assert!(back.writes.is_empty());
    assert_eq!(device::set_iso(&mut back,&d,100).unwrap(),0xface0064);
    assert_eq!(back.writes,vec![(IS+0x14c,0xface0064)]);
    assert!(!back.reads.contains(&(IS+0x12c)));
}

#[test]
fn sensor_mode_context_is_explicit_and_never_reads_write_only_selector() {
    let mut back=Back::new(0x72,1<<14,(1<<8)|(1<<12));
    let d=Device::discover(&mut back,"mock").unwrap();
    assert!(d.recognized&&d.feature_query_required);assert!(d.iso_values.is_empty());
    assert!(back.writes.is_empty());assert!(!back.reads.contains(&(CS+0x78)));
    assert!(!back.reads.contains(&(CS+0x30)));
    let d=Device::discover_with_feature_query(&mut back,"mock").unwrap();
    assert_eq!(d.iso_values,vec![50,100]);assert!(!d.feature_query_required);
    assert_eq!(back.writes,vec![(IS+0x2b4,0)]);
    assert!(!back.reads.contains(&(IS+0x2b4)));
}

#[test]
fn active_capture_blocks_context_and_iso_writes() {
    let mut back=Back::new(0x72,1<<14,(1<<8)|(1<<12));back.words.insert(TS+8,1);
    let d=Device::discover(&mut back,"mock").unwrap();
    assert!(Device::discover_with_feature_query(&mut back,"mock").is_err());
    assert!(device::set_iso(&mut back,&d,100).is_err());assert!(back.writes.is_empty());
}

#[test]
fn unavailable_capabilities_preserve_known_model_without_enabling_controls() {
    let mut back=Back::new(0x50,1<<17,0);back.fail_caps=true;
    let d=Device::discover(&mut back,"mock").unwrap();
    assert_eq!(d.model,"H 25");assert!(d.recognized);assert!(!d.supported);
    assert!(d.capability_error.is_some());assert!(d.iso_values.is_empty());
    assert!(device::set_iso(&mut back,&d,50).is_err());assert!(back.writes.is_empty());
}

#[test]
fn unknown_model_never_probes_or_writes_guessed_registers() {
    let mut back=Back::new(0x99999,1<<14,0);
    let d=Device::discover(&mut back,"mock").unwrap();
    assert!(!d.recognized);assert!(back.reads.is_empty());
    assert!(device::set_iso(&mut back,&d,50).is_err());assert!(back.writes.is_empty());
}

#[test]
fn completion_status_reports_the_implemented_legacy_route_without_camera_io() {
    use phaseone::features::FeatureSet;
    let h25=FeatureSet::from_model_and_caps(0x50,&[50,100,200,400],0x1b82b6ff,1,Some(50),None);
    assert!(h25.transfer_status.hardware_supported);
    assert!(h25.transfer_status.implemented && h25.transfer_status.ready);
    let lightphase=FeatureSet::from_model_and_caps(0x42,&[50,100],0x00163bbf,0,Some(50),None);
    assert!(!lightphase.transfer_status.hardware_supported && !lightphase.transfer_status.ready);
    let enhanced=FeatureSet::from_model_and_caps(0x50,&[50,100],0x1b82b6ff,1<<8,Some(50),None);
    assert!(enhanced.transfer_status.hardware_supported);
    assert!(!enhanced.transfer_status.implemented && !enhanced.transfer_status.ready);
    let other=FeatureSet::from_model_and_caps(0x51,&[50,100],1<<23,0,Some(50),None);
    assert!(other.transfer_status.hardware_supported && !other.transfer_status.ready);
}
