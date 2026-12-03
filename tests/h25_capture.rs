//! Complete H25 handshake against actual ROM identity and a deterministic transport.
use anyhow::{bail, ensure, Result};
use phaseone::{capture, device::Device, rom::Rom, transport::{Packet, PacketMeta, Transport}};
use serde_json::Value;
use std::{collections::BTreeMap, path::PathBuf, sync::atomic::{AtomicUsize, Ordering}, time::{Duration, Instant}};

const CS: u64 = 0xfffff0003000;
const IS: u64 = 0xfffff0002000;
const TS: u64 = 0xfffff0001000;
const RAW: usize = 4134 * 5488 * 2;

struct Back {
    words: BTreeMap<u64, u32>,
    writes: Vec<(u64, u32)>,
    reads: Vec<u64>,
    actions: Vec<&'static str>,
    ack: u32,
    pre_status: u32,
    remaining: usize,
    slot: u32,
    sequence: u32,
    counter: u32,
    running: bool,
    started: bool,
    disabled_at: Option<Instant>,
    settle: Vec<Duration>,
    require_remote: bool,
    remote_delivered: bool,
    fail_after_command_delivery: bool,
    remote_wait_polls: usize,
    pause_once_after_first_payload: bool,
}
impl Back {
    fn new() -> Self {
        Self { words: BTreeMap::from([
            (CS+4,4134),(CS+8,5488),(CS+0x20,1000),(CS+0x30,50),
            (CS+0x38,0x4000),(CS+0x44,0x1b82b6ff),(CS+0x48,1),(CS+0x6c,0x02001000),
            (IS+0x12c,0xabcd0001),(IS+0x104,1),(IS+0x108,0),(IS+0x10c,4133),
            (IS+0x110,0),(IS+0x114,5487),(TS,0),(TS+4,255),(TS+8,0),
        ]), writes: vec![], reads: vec![], actions: vec![], ack: 0, pre_status: 0,
            remaining: 0, slot: 0, sequence: 1, counter: 137040, running: false,
            started: false, disabled_at: None, settle: vec![],
            require_remote: false, remote_delivered: false,
            fail_after_command_delivery: false, remote_wait_polls: 0,
            pause_once_after_first_payload: false }
    }
    fn device(&mut self) -> Device {
        let d = Device::discover(self, "fixture/h25").unwrap();
        assert_eq!(d.guid,"00e05800008404a9");
        assert_eq!(d.serial.as_deref(),Some("CC001193"));
        assert_eq!(d.model_id,Some(0x50));
        assert!(d.supported,"{}",d.support_reason);
        d
    }
}
impl Transport for Back {
    fn rom(&mut self) -> Result<Vec<u32>> {
        Ok(Rom::from_wire(include!("../fixtures/h25-cc001193-rom.rs"))?.words)
    }
    fn generation(&self) -> u32 { 45 }
    fn read(&mut self, address: u64) -> Result<u32> {
        self.reads.push(address);
        if address==CS+0x60 { return Ok(self.counter); }
        if address==TS+0x14 { return Ok(self.ack); }
        if address==TS+0x18 {
            return Ok(if self.started && self.remaining==0 {0x30}
                else if self.started {0x10} else {self.pre_status});
        }
        Ok(*self.words.get(&address).unwrap_or(&0))
    }
    fn write(&mut self,address:u64,value:u32)->Result<()> {
        self.writes.push((address,value));
        if address==IS+0x208 {
            ensure!(self.words[&(TS+8)]==0 && value==0,"Normal preparation must precede transfer enable");
        }
        if address==TS+8 {
            if value&1==1 {
                ensure!(self.running,"RX must precede camera enable");
                self.actions.push(if value&0x8000!=0 {"enable_dark"}else{"enable"});
            } else if value==0 {
                self.actions.push("disable");
                self.disabled_at=Some(Instant::now());
            }
        }
        if address==TS+0x10 {
            ensure!(value==0x81000000,"unexpected stream command");
            ensure!(self.running && self.words.get(&(TS+8)).is_some_and(|v|v&1==1),"stream command before receiver/enable");
            self.started=true;self.actions.push("stream81");
        }
        if address==IS+0x1fc && value&0xffff==5 {
            ensure!(self.running && self.started,"dark command must follow BeginTransfer");
            ensure!(self.words[&(TS+8)]&0x8000!=0,"dark enable must precede command 5");
            self.words.insert(IS+0x0c,self.words[&(IS+0x100)]&0xffff);
            self.actions.push("dark5");
        }
        if address==IS+0x1fc && value&0xffff==4 {
            ensure!(self.running && self.started && self.words[&(TS+8)]==1,
                    "normal remote command must follow RX, normal enable and BeginTransfer");
            self.actions.push("remote4");
            self.remote_delivered=true;
            self.words.insert(address,value);
            if self.fail_after_command_delivery {
                bail!("injected lost acknowledgement after remote command delivery");
            }
        }
        self.words.insert(address,value);Ok(())
    }
    fn rx_start(&mut self,bytes:u32,slots:u32,speed:u32)->Result<u32> {
        ensure!((bytes,slots,speed)==(4096,11089+256,2),"wrong H25 DMA geometry");
        self.running=true;self.started=false;self.remaining=RAW;self.slot=0;self.sequence=1;
        self.actions.push("rx_start");Ok(3)
    }
    fn rx_next(&mut self,capacity:usize,timeout_ms:u32)->Result<Option<Packet>> {
        ensure!(capacity==4096 && self.running && self.started,"invalid receive state");
        if self.require_remote && !self.remote_delivered {
            self.remote_wait_polls+=1;
            std::thread::sleep(Duration::from_millis(u64::from(timeout_ms)));
            return Ok(None);
        }
        // Force an idle poll beyond the native request delay after the first
        // external payload, so the skip test cannot pass merely by finishing
        // its synthetic frame before the request deadline.
        if self.slot==1 && self.pause_once_after_first_payload {
            self.pause_once_after_first_payload=false;
            std::thread::sleep(Duration::from_millis(1100));
            return Ok(None);
        }
        let payload = if self.slot==0 { vec![0x80,0,0,1,0,0,0,0] } else {
            if self.remaining==0 { bail!("read beyond completed RAW"); }
            let n=self.remaining.min(4092);
            let mut payload=(0x40000000|self.sequence).to_be_bytes().to_vec();
            for _ in 0..n/2 { payload.extend_from_slice(&[0x12,0x34]); }
            self.remaining-=n;self.sequence+=1;
            if self.remaining==0 { self.counter+=1; }
            payload
        };
        let meta=PacketMeta {length:payload.len() as u32,generation:45,slot:self.slot,..Default::default()};
        self.slot+=1;Ok(Some(Packet{meta,payload}))
    }
    fn rx_stop(&mut self)->Result<()> {
        ensure!(self.words.get(&(TS+8))==Some(&0),"camera must disable before RX stop");
        self.settle.push(self.disabled_at.expect("disable timestamp").elapsed());
        self.running=false;self.actions.push("rx_stop");Ok(())
    }
}
struct Temp(PathBuf);
impl Temp {
    fn new()->Self {
        static NEXT:AtomicUsize=AtomicUsize::new(0);
        let p=std::env::temp_dir().join(format!("h25-capture-test-{}-{}",std::process::id(),NEXT.fetch_add(1,Ordering::SeqCst)));
        std::fs::create_dir(&p).unwrap();Self(p)
    }
}
impl Drop for Temp {fn drop(&mut self){let _=std::fs::remove_dir_all(&self.0);}}

#[test]
fn two_full_h25_frames_use_original_start_done_cleanup_and_software_iso() {
    let mut back=Back::new();let d=back.device();let temp=Temp::new();
    let result=capture::listen_with_rearm_delay(&mut back,&d,400,&temp.0,Duration::from_secs(30),2,Duration::ZERO,|_|{}).unwrap();
    assert_eq!(result["frames"],2);assert_eq!(back.counter,137042);
    assert_eq!(back.actions,["rx_start","enable","stream81","disable","rx_stop","rx_start","enable","stream81","disable","rx_stop"]);
    assert!(back.settle.iter().all(|d|*d>=Duration::from_millis(100)));
    assert_eq!(back.writes.iter().filter(|&&(a,v)|a==TS+0x10&&v==0x81000000).count(),2);
    assert_eq!(back.writes.iter().filter(|&&(a,v)|a==IS+0x208&&v==0).count(),2);
    for mode_index in back.writes.iter().enumerate().filter_map(|(i,&(a,_))|(a==IS+0x208).then_some(i)) {
        assert_eq!(back.writes[mode_index+1].0,IS+0x12c,"native CameraMode precedes Gain");
    }
    assert!(!back.writes.iter().any(|&(a,_)|a==IS+0x200||a==IS+0x1fc||a==TS+0x18));
    assert_eq!(back.words[&(TS+8)],0);assert_eq!(back.words[&(TS+4)],255);assert_eq!(back.words[&TS],0);
    assert_eq!(back.words[&(IS+0x12c)],0xabcd0001);
    for frame in ["frame-000001","frame-000002"] {
        let p=temp.0.join(frame);
        let meta:Value=serde_json::from_slice(&std::fs::read(p.join("meta.json")).unwrap()).unwrap();
        assert_eq!(meta["iso"],400);assert_eq!(meta["software_gain"],4);
        assert_eq!(meta["raw_width"],4134);assert_eq!(meta["raw_height"],5488);
        assert_eq!(meta["packet_header_bytes"],4);assert_eq!(meta["image_packets"],11089);
        assert_eq!(meta["live_bb01"],false);
        let raw=std::fs::read(p.join("sensor-u16le.bin")).unwrap();
        assert_eq!(raw.len(),RAW);assert_eq!(&raw[..4],&[0x34,0x12,0x34,0x12]);
        assert_eq!(&raw[RAW-2..],&[0x34,0x12]);
    }
}

#[test]
fn native_ack_and_unknown_transfer_status_are_rejected_and_cleaned_up() {
    for (ack,status) in [(1,0),(u32::MAX,0),(0,0x99)] {
        let mut back=Back::new();back.ack=ack;back.pre_status=status;
        let d=back.device();let temp=Temp::new();
        assert!(capture::capture(&mut back,&d,50,&temp.0,Duration::from_secs(30),|_|{}).is_err());
        assert!(!temp.0.join("sensor-u16le.bin").exists());
        assert_eq!(back.words[&(TS+8)],0);assert!(!back.running);
        assert_eq!(back.words[&(IS+0x12c)],0xabcd0001);
        assert!(back.settle.iter().all(|d|*d>=Duration::from_millis(100)));
    }
}

#[test]
fn normal_preparation_respects_capability_and_preserves_non_normal_mode() {
    for (cap48,mode) in [(0,0),(1,4)] {
        let mut back=Back::new();back.words.insert(CS+0x48,cap48);
        back.words.insert(IS+0x208,mode);back.ack=1;
        let d=back.device();let temp=Temp::new();
        // Fail at the later, independently checked stream ACK, after mode
        // preparation; neither an unsupported nor selected Low mode is reset.
        let error=capture::capture(&mut back,&d,50,&temp.0,Duration::from_secs(30),|_|{}).unwrap_err();
        assert!(format!("{error:#}").contains("stream command rejected"));
        assert!(!back.writes.iter().any(|&(a,_)|a==IS+0x208));
        assert_eq!(back.words[&(IS+0x208)],mode);
        if cap48==0 {assert!(!back.reads.contains(&(IS+0x208)));}
    }
}

#[test]
fn dark_transfer_uses_tscsr_dark_bit_begin_transfer_then_command5_and_restores() {
    let mut back=Back::new();back.words.insert(IS+0x100,0xabcd0007);back.words.insert(IS+0x1fc,0x12340000);
    let d=back.device();let temp=Temp::new();
    let reference=serde_json::json!({"model_id":80,"raw_width":4134,"raw_height":5488,"cfa":"GBRG",
        "serial":d.serial,"guid":d.guid,"iso":50,"sensor_sha256":"0".repeat(64),"factory_black_corrected":false,
        "camera_status":{"exposure_microseconds":1_000_000}});
    capture::capture_dark(&mut back,&d,&reference,&temp.0,Duration::from_secs(30),|_|{}).unwrap();
    assert_eq!(back.actions,["rx_start","enable_dark","stream81","dark5","disable","rx_stop"]);
    assert!(back.writes.contains(&(TS+8,0x18001)));
    assert!(back.writes.contains(&(IS+0x100,0xabcd03e8)));
    assert_eq!(back.words[&(IS+0x100)],0xabcd0007);
    assert!(!back.writes.iter().any(|&(address,_)|address==CS+8));
    assert_eq!(back.writes.iter().filter(|&&(address,_)|address==IS+0x1fc).count(),1,"never replay command during restore");
    assert!(back.settle.iter().all(|d|*d>=Duration::from_millis(100)));
    let meta:Value=serde_json::from_slice(&std::fs::read(temp.0.join("meta.json")).unwrap()).unwrap();
    assert_eq!(meta["frame_kind"],"dark");assert_eq!(meta["dark_reference"]["exposure_microseconds"],1_000_000);
    assert_eq!(meta["factory_black_corrected"],false);
}

#[test]
fn dark_transfer_rejects_other_serial_before_writes_and_bad_ack_restores_integration() {
    let mut back=Back::new();back.words.insert(IS+0x100,77);let d=back.device();
    let mut reference=serde_json::json!({"model_id":80,"raw_width":4134,"raw_height":5488,"cfa":"GBRG",
        "serial":"CC999999","guid":d.guid,"iso":50,"sensor_sha256":"0".repeat(64),"factory_black_corrected":false,
        "camera_status":{"exposure_microseconds":1_000_000}});
    let temp=Temp::new();let before=back.writes.len();
    assert!(capture::capture_dark(&mut back,&d,&reference,&temp.0,Duration::from_secs(30),|_|{}).is_err());
    assert_eq!(back.writes.len(),before);
    reference["serial"]=serde_json::json!(d.serial);back.ack=1;
    assert!(capture::capture_dark(&mut back,&d,&reference,&temp.0,Duration::from_secs(30),|_|{}).is_err());
    assert_eq!(back.words[&(IS+0x100)],77);assert_eq!(back.words[&(TS+8)],0);assert!(!back.running);
    assert!(!back.writes.iter().any(|&(address,_)|address==IS+0x1fc));
}

#[test]
fn remote_once_waits_for_armed_normal_begin_transfer_and_never_replays_command() {
    let mut back=Back::new();
    back.require_remote=true;
    back.words.insert(IS+0x1fc,0x13570005);
    let d=back.device();let temp=Temp::new();let mut events=vec![];
    capture::capture_remote_once(&mut back,&d,50,&temp.0,Duration::from_secs(30),
        &phaseone::calibration::CaptureCalibration::not_requested(),|event|events.push(event)).unwrap();
    assert!(back.remote_wait_polls>=1);
    assert_eq!(back.actions,["rx_start","enable","stream81","remote4","disable","rx_stop"]);
    assert_eq!(back.writes.iter().filter(|&&(a,_)|a==IS+0x1fc).copied().collect::<Vec<_>>(),
               [(IS+0x1fc,0x13570004)]);
    assert_eq!(back.words[&(IS+0x1fc)],0x13570004,"cleanup must not replay the previous command5");
    assert!(back.writes.iter().filter(|&&(a,_)|a==TS+8).all(|&(_,v)|v==0||v==1));
    assert!(!back.actions.contains(&"dark5"));
    assert!(back.settle.iter().all(|d|*d>=Duration::from_millis(100)));
    let armed=events.iter().position(|e|e["event"]=="armed").unwrap();
    let requested=events.iter().position(|e|e["event"]=="native_remote_capture_request").unwrap();
    assert!(requested>armed);
    assert!(events[requested]["armed_elapsed_ms"].as_u64().unwrap()>=1000);
    let report:Value=serde_json::from_slice(&std::fs::read(temp.0.join("capture.json")).unwrap()).unwrap();
    assert_eq!(report["complete"],true);
    assert_eq!(report["software_remote_request_attempted"],true);
    assert_eq!(report["remote_capture_attempt"]["write_acknowledged"],true);
    assert_eq!(report["remote_capture_attempt"]["value"],0x13570004u32);
    assert_eq!(report["remote_capture_attempt"]["ccd_activation_verified"],false);
}

#[test]
fn remote_once_lost_ack_is_ambiguous_but_never_retried_or_restored() {
    let mut back=Back::new();
    back.require_remote=true;
    back.fail_after_command_delivery=true;
    back.words.insert(IS+0x1fc,0xbeef0005);
    let d=back.device();let temp=Temp::new();let mut events=vec![];
    let error=capture::capture_remote_once(&mut back,&d,50,&temp.0,Duration::from_secs(30),
        &phaseone::calibration::CaptureCalibration::not_requested(),|event|events.push(event)).unwrap_err();
    assert!(format!("{error:#}").contains("lost acknowledgement after remote command delivery"));
    assert_eq!(back.actions,["rx_start","enable","stream81","remote4","disable","rx_stop"]);
    assert_eq!(back.writes.iter().filter(|&&(a,_)|a==IS+0x1fc).copied().collect::<Vec<_>>(),
               [(IS+0x1fc,0xbeef0004)]);
    assert_eq!(back.words[&(IS+0x1fc)],0xbeef0004,"failed ACK must not cause cleanup replay");
    assert!(!back.running && !temp.0.join("sensor-u16le.bin").exists());
    let report:Value=serde_json::from_slice(&std::fs::read(temp.0.join("capture.json")).unwrap()).unwrap();
    assert_eq!(report["complete"],false);assert_eq!(report["cleanup_ok"],true);
    assert_eq!(report["software_remote_request_attempted"],true);
    assert_eq!(report["software_remote_request_skipped"],false);
    assert_eq!(report["remote_capture_attempt"]["write_acknowledged"],false);
    assert_eq!(report["remote_capture_attempt"]["value"],0xbeef0004u32);
    assert_eq!(events.iter().filter(|e|e["event"]=="native_remote_capture_request").count(),1);
}

#[test]
fn remote_once_skips_request_if_external_payload_precedes_delayed_idle_poll() {
    let mut back=Back::new();
    back.pause_once_after_first_payload=true;
    back.words.insert(IS+0x1fc,0xabcd0005);
    let d=back.device();let temp=Temp::new();let mut events=vec![];
    capture::capture_remote_once(&mut back,&d,50,&temp.0,Duration::from_secs(30),
        &phaseone::calibration::CaptureCalibration::not_requested(),|event|events.push(event)).unwrap();
    assert!(!back.writes.iter().any(|&(a,_)|a==IS+0x1fc));
    assert_eq!(back.words[&(IS+0x1fc)],0xabcd0005);
    assert_eq!(back.actions,["rx_start","enable","stream81","disable","rx_stop"]);
    assert!(!events.iter().any(|e|e["event"]=="native_remote_capture_request"));
    let report:Value=serde_json::from_slice(&std::fs::read(temp.0.join("capture.json")).unwrap()).unwrap();
    assert_eq!(report["complete"],true);
    assert_eq!(report["software_remote_request_attempted"],false);
    assert_eq!(report["software_remote_request_skipped"],true);
    assert!(report["remote_capture_attempt"].is_null());
}
