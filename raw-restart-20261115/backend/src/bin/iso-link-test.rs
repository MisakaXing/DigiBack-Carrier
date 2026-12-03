//! Finite host-to-host test. No camera CSR, reset, power or firmware operations.
#[path = "../diagnostic_rx.rs"]
mod diagnostic_rx;
use anyhow::{ensure, Context, Result};
use phaseone_raw_backend::{abi, Device, IsoConfig};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::{fs::{self, File, OpenOptions}, io::{self, Write}, os::{fd::AsRawFd, unix::fs::OpenOptionsExt}, path::PathBuf, time::{Duration, Instant}};

const CLOSURE: u64 = 0x49534f5445535431;
fn packet(index: usize, bytes: usize, seed: u32) -> Vec<u8> {
    let mut p = vec![0u8; bytes];
    for (j, c) in p.chunks_exact_mut(4).enumerate() {
        let word = match j {
            0 => 0x40000000 | (index as u32 + 1),
            1 => seed,
            2 => !(index as u32 + 1),
            _ => match index % 4 {
                0 => 0x11111111,
                1 => 0x55555555,
                2 => 0xaaaaaaaa,
                _ => seed.wrapping_add((index as u32).wrapping_mul(0x9e3779b9))
                    .wrapping_add((j as u32).wrapping_mul(0x01030507)).rotate_left((j % 31) as u32),
            },
        };
        c.copy_from_slice(&word.to_be_bytes());
    }
    p
}
fn put(path: PathBuf, value: &Value) -> Result<()> {
    let mut f = OpenOptions::new().write(true).create_new(true).open(path)?;
    writeln!(f, "{}", serde_json::to_string_pretty(value)?)?;
    f.sync_all()?;
    Ok(())
}
fn ioctl<T>(fd: i32, cmd: u64, arg: &mut T) -> Result<i32> {
    let n = unsafe { libc::ioctl(fd, cmd as _, arg) };
    if n < 0 { return Err(io::Error::last_os_error()).with_context(|| format!("ioctl {cmd:#x}")); }
    Ok(n)
}
fn tx_completion_count(b:&[u8])->Result<usize> {
    ensure!(b.len()>=20,"short TX event");
    let headers=u32::from_ne_bytes(b[16..20].try_into()?) as usize;
    // Flexible-array offset=20, sizeof(prefix)=24 on AArch64. Linux may
    // return sizeof(prefix)+header_length, leaving four tail padding bytes.
    ensure!(headers%4==0 && (b.len()==20+headers || b.len()==24+headers),"TX timestamp event length");
    Ok(headers/4)
}
struct Tx {
    file: File,
    ptr: *mut libc::c_void,
    len: usize,
    handle: Option<u32>,
}
impl Tx {
    fn stop(&mut self) -> Result<()> {
        if let Some(handle) = self.handle {
            ioctl(self.file.as_raw_fd(), abi::STOP_ISO, &mut abi::Handle { handle })?;
        }
        Ok(())
    }
}
impl Drop for Tx {
    fn drop(&mut self) {
        let _ = self.stop();
        if !self.ptr.is_null() { unsafe { libc::munmap(self.ptr, self.len); } }
    }
}
fn transmit(device: &Device, out: &PathBuf, count: usize, size: usize, speed: u32, seed: u32) -> Result<Value> {
    let file = OpenOptions::new().read(true).write(true).custom_flags(libc::O_NONBLOCK | libc::O_CLOEXEC).open(&device.info.path)?;
    let fd = file.as_raw_fd();
    let mut reset = abi::BusReset::default();
    ioctl(fd, abi::GET_INFO, &mut abi::GetInfo { version:5, bus_reset:(&mut reset as *mut _) as u64, bus_reset_closure:CLOSURE, ..Default::default() })?;
    ensure!(reset.generation == device.info.bus.generation && reset.node_id == device.info.bus.node_id, "TX epoch mismatch");
    let mut tx = Tx { file, ptr:std::ptr::null_mut(), len:0, handle:None };
    let mut c = abi::CreateIsoContext { context_type:0, header_size:0, channel:0, speed, closure:CLOSURE, handle:0 };
    ioctl(fd, abi::CREATE_ISO_CONTEXT, &mut c)?;
    tx.handle=Some(c.handle);
    let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) } as usize;
    ensure!(page.is_power_of_two(), "invalid page size");
    tx.len=(count*size+page-1)&!(page-1);
    let ptr=unsafe { libc::mmap(std::ptr::null_mut(),tx.len,libc::PROT_WRITE,libc::MAP_SHARED,fd,0) };
    ensure!(ptr != libc::MAP_FAILED,"TX mmap: {}",io::Error::last_os_error());
    tx.ptr=ptr;
    let mut sent=File::create(out.join("tx-payload.bin"))?;
    let mut hash=Sha256::new();
    for i in 0..count {
        let p=packet(i,size,seed);
        unsafe { std::ptr::copy_nonoverlapping(p.as_ptr(),(ptr as *mut u8).add(i*size),size); }
        sent.write_all(&p)?; hash.update(&p);
    }
    sent.sync_all()?;
    // UAPI: no inline header; the DMA payload supplies the entire wire body.
    let descriptors:Vec<u32>=(0..count).map(|i| size as u32 | if i%32==31 || i+1==count {1<<16} else {0}).collect();
    let mut done=0usize;
    let deadline=Instant::now()+Duration::from_secs(10);
    while done<count {
        device.check_generation()?;
        let old_packets=unsafe { descriptors.as_ptr().add(done) } as u64;
        let old_data=unsafe { (ptr as *mut u8).add(done*size) } as u64;
        let old_size=((count-done)*4) as u32;
        let mut q=abi::QueueIso { packets:old_packets,data:old_data,size:old_size,handle:c.handle };
        let n=ioctl(fd,abi::QUEUE_ISO,&mut q)? as usize;
        ensure!(q.size<=old_size && (old_size-q.size)%4==0,"invalid TX queue remainder");
        let accepted=((old_size-q.size)/4) as usize;
        ensure!(n==accepted && q.packets==old_packets+(accepted*4) as u64 && q.data==old_data+(accepted*size) as u64,"TX queue cursor mismatch");
        done+=accepted;
        ensure!(Instant::now()<deadline,"TX queue timeout");
        if accepted==0 { std::thread::sleep(Duration::from_millis(10)); }
    }
    device.check_generation()?;
    ioctl(fd,abi::START_ISO,&mut abi::StartIso { cycle:-1,sync:0,tags:0,handle:c.handle })?;
    put(out.join("started.json"),&json!({"role":"tx","count":count,"size":size,"speed":speed,"seed":seed,"peer":device.info,"irm_owner":"receiver"}))?;
    let mut completed=0usize;
    let mut events=File::create(out.join("tx-events.jsonl"))?;
    let mut buf=vec![0u8;1024*1024];
    let deadline=Instant::now()+Duration::from_secs(30);
    let run=(|| -> Result<()> {
        while completed<count {
            ensure!(Instant::now()<deadline,"TX completion timeout");
            device.check_generation()?;
            let mut p=libc::pollfd { fd, events:libc::POLLIN,revents:0 };
            let ready=unsafe { libc::poll(&mut p,1,250) };
            ensure!(ready>=0,"TX poll error");
            if ready==0 {continue;}
            ensure!(p.revents & (libc::POLLERR|libc::POLLHUP|libc::POLLNVAL)==0,"TX fd error");
            let n=unsafe {libc::read(fd,buf.as_mut_ptr().cast(),buf.len())};
            ensure!(n>=20,"TX short/error event: {n}");
            let b=&buf[..n as usize];
            let closure=u64::from_ne_bytes(b[..8].try_into()?);
            let kind=u32::from_ne_bytes(b[8..12].try_into()?);
            writeln!(events,"{}",json!({"raw_event":b}))?;
            ensure!(closure==CLOSURE && kind==abi::EVENT_ISO_INTERRUPT,"unexpected TX event/reset {kind}");
            completed+=tx_completion_count(b)?;
            ensure!(completed<=count,"too many TX completions");
        }
        device.check_generation()?; Ok(())
    })();
    let stop=tx.stop();
    Ok(json!({"role":"tx","requested_packets":count,"completed_packets":completed,"bytes":count*size,"payload_sha256":format!("{:x}",hash.finalize()),"error":run.err().map(|e|format!("{e:#}")),"cleanup_ok":stop.is_ok(),"cleanup_error":stop.err().map(|e|format!("{e:#}"))}))
}
fn receive(device:&Device,out:&PathBuf,count:usize,size:usize,mode:&str,seed:u32)->Result<Value> {
    let mut rx=diagnostic_rx::Receiver::open(device,mode,IsoConfig {channel:0,bandwidth:4915,slot_count:count+256,slot_size:size,interrupt_every:1,tags:15},8,Duration::from_secs(5))?;
    let mut actual=File::create(out.join("rx-payload.bin"))?;
    let mut events=File::create(out.join("rx-events.jsonl"))?;
    let mut received=0usize;
    let mut mismatch_packets=0usize;
    let mut mismatch_bytes=0usize;
    let mut first_mismatch=None;
    let mut nonzero=0usize;
    let mut hash=Sha256::new();
    let run=(|| -> Result<()> {
        let deadline=Instant::now()+Duration::from_secs(10);
        while !rx.queue_all()?.complete {ensure!(Instant::now()<deadline,"RX queue timeout");std::thread::sleep(Duration::from_millis(10));}
        let (_,ready)=rx.start()?;
        put(out.join("ready.json"),&json!({"role":"rx","count":count,"size":size,"seed":seed,"mode":mode,"host":ready,"peer":device.info}))?;
        println!("RX_READY");
        let deadline=Instant::now()+Duration::from_secs(90);
        while received<count {
            ensure!(Instant::now()<deadline,"RX payload timeout");
            if let Some(batch)=rx.poll_batch(Duration::from_millis(250))? {
                writeln!(events,"{}",batch.evidence)?;
                for p in batch.packets {
                    actual.write_all(&p.payload)?;hash.update(&p.payload);
                    nonzero+=p.payload.iter().filter(|&&v|v!=0).count();
                    let expected=packet(received,size,seed);
                    let diffs=p.payload.iter().zip(&expected).filter(|(a,b)|a!=b).count()+p.payload.len().abs_diff(size);
                    if diffs>0 || !p.issues.is_empty() {
                        mismatch_packets+=1;mismatch_bytes+=diffs;
                        if first_mismatch.is_none() {first_mismatch=Some(json!({"packet":received,"received_length":p.payload.len(),"differences":diffs,"prefix":p.payload.iter().take(32).copied().collect::<Vec<_>>(),"issues":p.issues}));}
                    }
                    received+=1;ensure!(received<=count,"unexpected extra packet");
                }
            }
        }
        device.check_generation()?;Ok(())
    })();
    let mut cleanup_errors=Vec::new();
    if let Err(e)=rx.stop(){cleanup_errors.push(format!("stop:{e:#}"));}
    let snapshot=match rx.snapshot(){Ok(s)=>{fs::write(out.join("dma-stopped.bin"),s.bytes)?;put(out.join("dma-stopped.json"),&s.metadata)?;Some(s.summary)},Err(e)=>{cleanup_errors.push(format!("snapshot:{e:#}"));None}};
    if let Err(e)=rx.release_resources(Duration::from_secs(3)){cleanup_errors.push(format!("resources:{e:#}"));}
    if let Err(e)=rx.finish(){cleanup_errors.push(format!("finish:{e:#}"));}
    actual.sync_all()?;events.sync_all()?;
    let error=run.err().map(|e|format!("{e:#}"));
    Ok(json!({"role":"rx","rx_mode":mode,"requested_packets":count,"received_packets":received,"packet_bytes":size,"mismatch_packets":mismatch_packets,"mismatch_bytes":mismatch_bytes,"first_mismatch":first_mismatch,"nonzero_bytes":nonzero,"payload_sha256":format!("{:x}",hash.finalize()),"error":error,"snapshot":snapshot,"cleanup_ok":cleanup_errors.is_empty(),"cleanup_errors":cleanup_errors,"verified":error.is_none() && mismatch_packets==0 && received==count && cleanup_errors.is_empty()}))
}
fn main()->Result<()> {
    let args:Vec<String>=std::env::args().collect();
    ensure!(args.len()==10,"usage: iso-link-test tx|rx /dev/fwPEER PEER_GUID OUT COUNT BYTES SPEED ppb|buffer-fill SEED_HEX");
    let role=&args[1]; let out=PathBuf::from(&args[4]);
    let count:usize=args[5].parse()?;let size:usize=args[6].parse()?;let speed:u32=args[7].parse()?;
    let seed=u32::from_str_radix(&args[9],16)?;
    ensure!(matches!(role.as_str(),"rx"|"tx") && (1..=11089).contains(&count) && [512,2048,4096].contains(&size) && speed<=2 && size<=1024usize<<speed,"invalid finite test shape");
    ensure!(["ppb","buffer-fill"].contains(&args[8].as_str()),"invalid receive mode");
    fs::create_dir(&out)?;
    let result=(|| -> Result<Value> {
        let device=Device::open(&args[2])?;
        ensure!(device.info.rom.identity.guid==u64::from_str_radix(&args[3],16)?,"wrong peer GUID");
        ensure!(device.info.bus.node_id!=device.info.bus.local_node_id,"requires remote peer, not loopback");
        ensure!(device.path_speed()?>=speed,"requested speed exceeds peer path");
        put(out.join("device.json"),&json!(device.info))?;
        if role=="tx" {transmit(&device,&out,count,size,speed,seed)} else {receive(&device,&out,count,size,&args[8],seed)}
    })();
    let report=match result {Ok(v)=>v,Err(e)=>json!({"role":role,"error":format!("{e:#}"),"verified":false})};
    put(out.join("result.json"),&report)?;println!("{}",report);
    ensure!(report.get("error").is_some_and(Value::is_null) && report["cleanup_ok"]==true && (role=="tx" || report["verified"]==true),"link test failed; evidence saved");
    Ok(())
}
#[cfg(test)] mod tests {
    use super::*;
    #[test] fn tx_event_accepts_abi_tail_padding_but_not_truncation(){
        for len in [148,152] {let mut b=vec![0;len];b[16..20].copy_from_slice(&128u32.to_ne_bytes());assert_eq!(tx_completion_count(&b).unwrap(),32);}
        for len in [147,149,153] {let mut b=vec![0;len];b[16..20].copy_from_slice(&128u32.to_ne_bytes());assert!(tx_completion_count(&b).is_err());}
    }
    #[test] fn patterns_detect_corruption_and_sequence(){
        for size in [512,2048,4096] {for i in 0..8 {
            let p=packet(i,size,0x12345678);assert_eq!(p.len(),size);
            assert_eq!(u32::from_be_bytes(p[..4].try_into().unwrap()),0x40000000|i as u32+1);
            assert_ne!(p,packet(i+1,size,0x12345678));assert_ne!(p,packet(i,size,0x12345679));
            let mut bad=p.clone();bad[size-1]^=1;assert_ne!(p,bad);
        }}
    }
}
