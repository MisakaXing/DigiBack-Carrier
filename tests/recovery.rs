use anyhow::{bail, Result};
use phaseone::{device::{self,Device},rom::Rom,transport::{Transport,Packet}};
const TS:u64=0xfffff0015e08;
struct Mock { state:u32, generation:u32, writes:Vec<(u64,u32)>, reset_read:bool, reset_write:bool, bad_readback:bool, fail_write:bool }
impl Mock { fn new(state:u32)->Self{Self{state,generation:7,writes:vec![],reset_read:false,reset_write:false,bad_readback:false,fail_write:false}}
fn device(&self)->Device{let mut d=Device::identify("mock",Rom::from_wire(include!("../fixtures/bb010542-rom.rs")).unwrap(),7).unwrap();d.supported=true;d}}
impl Transport for Mock {
fn rom(&mut self)->Result<Vec<u32>>{unreachable!()}
fn generation(&self)->u32{self.generation}
fn read(&mut self,a:u64)->Result<u32>{assert_eq!(a,TS);if self.reset_read{self.generation+=1;}Ok(if self.bad_readback&&!self.writes.is_empty(){1}else{self.state})}
fn write(&mut self,a:u64,v:u32)->Result<()>{self.writes.push((a,v));if self.fail_write{bail!("injected write failure")}self.state=v;if self.reset_write{self.generation+=1;}Ok(())}
fn rx_start(&mut self,_:u32,_:u32,_:u32)->Result<u32>{unreachable!()}
fn rx_next(&mut self,_:usize,_:u32)->Result<Option<Packet>>{unreachable!()}
fn rx_stop(&mut self)->Result<()>{unreachable!()}
}
#[test] fn stops_only_known_transfer_word(){let mut t=Mock::new(1);let d=t.device();let r=device::recover_transfer(&mut t,&d,&d.guid).unwrap();assert_eq!(t.writes,vec![(TS,0)]);assert_eq!(r["recovered"],true);assert_eq!(r["ccd_sleep_sent"],false);}
#[test] fn idle_does_not_write(){let mut t=Mock::new(0);let d=t.device();let r=device::recover_transfer(&mut t,&d,&d.guid).unwrap();assert_eq!(r["recovered"],false);assert!(t.writes.is_empty());}
#[test] fn refuses_wrong_identity_unknown_model_and_flags(){for case in 0..4 {let mut t=Mock::new(if case==3 {0x8001}else{1});let mut d=t.device();if case==1{d.recognized=false;}let guid=if case==0{"00e0580000420a1f"}else if case==2{""}else{&d.guid};assert!(device::recover_transfer(&mut t,&d,guid).is_err());assert!(t.writes.is_empty());}}
#[test] fn reset_before_write_never_writes(){let mut t=Mock::new(1);let d=t.device();t.reset_read=true;assert!(device::recover_transfer(&mut t,&d,&d.guid).is_err());assert!(t.writes.is_empty());}
#[test] fn reset_after_write_never_claims_success(){let mut t=Mock::new(1);let d=t.device();t.reset_write=true;assert!(device::recover_transfer(&mut t,&d,&d.guid).is_err());assert_eq!(t.writes,vec![(TS,0)]);}
#[test] fn failed_write_and_bad_readback_never_claim_success(){for readback in [false,true]{let mut t=Mock::new(1);let d=t.device();t.fail_write=!readback;t.bad_readback=readback;assert!(device::recover_transfer(&mut t,&d,&d.guid).is_err());assert_eq!(t.writes,vec![(TS,0)]);}}

#[test] fn recovery_does_not_require_capability_or_geometry_queries(){let mut t=Mock::new(1);let mut d=t.device();d.supported=false;d.capability_error=Some("CS44 timeout".into());let r=device::recover_transfer(&mut t,&d,&d.guid).unwrap();assert_eq!(r["identity_only"],true);assert_eq!(t.writes,vec![(TS,0)]);}
