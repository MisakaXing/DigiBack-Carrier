//! One externally triggered, headerless legacy frame. No software wake/shutter command.
use crate::{
    calibration::CaptureCalibration,
    device::{Device, TRANSFER_DISABLE_SETTLE},
    transport::{Packet, Transport},
};
use anyhow::{bail, ensure, Context, Result};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::{
    fs::{self, File, OpenOptions},
    io::{BufWriter, Write},
    path::Path,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};

pub static CANCELLED: AtomicBool = AtomicBool::new(false);
/// Conservative test setting for the observed short-interval BB01 lockup.
/// This is not a delay recovered from Capture One.
pub const DEFAULT_REARM_DELAY: Duration = Duration::from_secs(5);
extern "C" fn cancel(_: libc::c_int) {
    CANCELLED.store(true, Ordering::Relaxed);
}
pub fn install_signal_handlers() {
    #[cfg(unix)]
    unsafe {
        libc::signal(libc::SIGINT, cancel as *const () as libc::sighandler_t);
        libc::signal(libc::SIGTERM, cancel as *const () as libc::sighandler_t);
    }
}

pub struct Frame {
    expected: usize,
    packet_bytes: usize,
    generation: u32,
    header_bytes: usize,
    pub image_packets: usize,
    pub transport_bytes: usize,
    pub wire: Vec<u8>,
    pub packets: usize,
}
impl Frame {
    pub fn new(expected: usize, packet_bytes: usize, generation: u32) -> Result<Self> {
        Self::with_header(expected, packet_bytes, generation, 0)
    }
    pub fn with_header(expected: usize, packet_bytes: usize, generation: u32, header_bytes: usize) -> Result<Self> {
        ensure!(
            expected > 0 && expected % 2 == 0 && expected <= 512 * 1024 * 1024,
            "invalid sensor byte count"
        );
        ensure!(
            packet_bytes > header_bytes && packet_bytes <= 4096 && packet_bytes % 4 == 0,
            "invalid packet capacity"
        );
        ensure!(matches!(header_bytes,0|4),"unsupported legacy header size");
        Ok(Self {
            expected,
            packet_bytes,
            generation,
            header_bytes,
            image_packets: 0,
            transport_bytes: 0,
            wire: Vec::with_capacity(expected + packet_bytes),
            packets: 0,
        })
    }
    pub fn push(&mut self, packet: &Packet) -> Result<bool> {
        ensure!(self.wire.len() < self.expected, "frame already complete");
        ensure!(
            packet.meta.generation == self.generation,
            "bus reset; packet generation changed; frame discarded"
        );
        ensure!(
            packet.meta.length as usize == packet.payload.len(),
            "packet length differs from payload"
        );
        let total = packet.payload.len();
        ensure!(
            packet.meta.slot as usize == self.packets,
            "missing, duplicated, or out-of-order DMA packet slot"
        );
        ensure!(
            total <= self.packet_bytes && total % 2 == 0,
            "invalid/odd ISO packet length"
        );
        self.transport_bytes += total;
        if total == 0 {
            self.packets += 1;
            return Ok(false);
        } // Empty bus packets carry no sensor samples.
        let payload = if self.header_bytes==4 {
            ensure!(total>=4,"truncated H25 packet header");
            let header=u32::from_be_bytes(packet.payload[..4].try_into().unwrap());
            let sequence=header&0x00ffffff;
            if packet.payload[0]!=0x40 {self.packets+=1;return Ok(false);}
            ensure!(sequence as usize==self.image_packets+1,"missing, duplicated or out-of-order H25 image packet: expected {}, got {}",self.image_packets+1,sequence);
            &packet.payload[4..]
        } else { &packet.payload[..] };
        let n=payload.len();
        let remaining = self.expected - self.wire.len();
        ensure!(
            n == self.packet_bytes-self.header_bytes || n >= remaining,
            "short packet before final sensor bytes; refusing shifted image"
        );
        self.wire.extend_from_slice(payload);
        self.image_packets += 1;
        self.packets += 1;
        Ok(self.wire.len() >= self.expected)
    }
    pub fn sensor_le(&self) -> Result<Vec<u8>> {
        ensure!(
            self.wire.len() >= self.expected,
            "incomplete frame; RAW withheld"
        );
        Ok(self.wire[..self.expected]
            .chunks_exact(2)
            .flat_map(|b| [b[1], b[0]])
            .collect())
    }
    pub fn trailing(&self) -> &[u8] {
        self.wire.get(self.expected..).unwrap_or(&[])
    }
}

/// Restoration is attempted on all unwinding paths, and never writes across a bus reset.
struct Session<'a, T: Transport> {
    transport: &'a mut T,
    generation: u32,
    saved: Vec<(u64, u32)>,
    ts_enable: u64,
    // C1 ReleaseChannel clears the packet-length field and sets channel=0xff;
    // it does not restore a potentially stale entry TS configuration.
    transfer_parameters: Option<(u64, u32)>,
    rx_attempted: bool,
    enable_attempted: bool,
    closed: bool,
    log: File,
}
impl<'a, T: Transport> Session<'a, T> {
    fn record(&mut self, mut value: Value) -> Result<()> {
        if let Some(object) = value.as_object_mut() {
            if let Ok(time) = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH) {
                object.insert("event_unix_ms".into(), json!(time.as_millis() as u64));
            }
        }
        serde_json::to_writer(&mut self.log, &value)?;
        self.log.write_all(b"\n")?;
        self.log.flush()?;
        Ok(())
    }
    fn checked_generation(&self) -> Result<()> {
        ensure!(
            self.transport.checked_generation()? == self.generation,
            "bus reset; active frame aborted"
        );
        Ok(())
    }
    fn read(&mut self, address: u64) -> Result<u32> {
        self.checked_generation()?;
        let value = self.transport.read(address)?;
        self.checked_generation()?;
        Ok(value)
    }
    fn save_write(&mut self, address: u64, value: u32) -> Result<()> {
        let old = self.read(address)?;
        self.saved.push((address, old)); // Save before attempting a potentially partial write.
        self.transport.write(address, value)?;
        ensure!(
            self.read(address)? == value,
            "register readback mismatch at 0x{address:012x}"
        );
        self.record(json!({"event":"write_verified","address":format!("0x{address:012x}"),"previous":old,"value":value}))
    }
    fn cleanup(&mut self) -> Result<()> {
        if self.closed {
            return Ok(());
        }
        self.closed = true;
        let mut errors = Vec::new();
        let topology = self.checked_generation();
        let topology_error = topology.as_ref().err().map(|e| format!("{e:#}"));
        let same_generation = topology.is_ok();
        let mut camera_stopped = !self.enable_attempted;
        if !self.enable_attempted && !self.saved.is_empty() && self.transfer_parameters.is_none() {
            let result = self.read(self.ts_enable).and_then(|state| {
                ensure!(state == 0, "image settings restore requires confirmed disabled transfer");
                Ok(())
            });
            camera_stopped = result.is_ok();
            if let Err(error) = result { errors.push(format!("{error:#}")); }
        }
        if self.enable_attempted {
            let mut settle_ms = 0;
            let result = if same_generation {
                self.transport.write(self.ts_enable, 0).and_then(|_| {
                    // Match original CaptureCore's disable-transfer boundary.
                    // Keep host RX/resources until firmware has had its settle time.
                    std::thread::sleep(TRANSFER_DISABLE_SETTLE);
                    settle_ms = TRANSFER_DISABLE_SETTLE.as_millis() as u64;
                    ensure!(self.transport.checked_generation()? == self.generation,
                            "bus reset during transfer-disable settle");
                    ensure!(
                        self.transport.read(self.ts_enable)? == 0,
                        "TS disable readback failed"
                    );
                    Ok(())
                })
            } else {
                Err(anyhow::anyhow!("camera disable skipped: {}", topology_error.as_deref().unwrap_or("topology unavailable")))
            };
            camera_stopped = result.is_ok();
            if let Err(e) = &result {
                errors.push(e.to_string())
            }
            let _=self.record(json!({"event":"restore_disable_transfer","ok":result.is_ok(),"settle_ms":settle_ms,"error":result.err().map(|e|e.to_string())}));
        }
        if self.rx_attempted {
            let result = self.transport.rx_stop();
            if let Err(e) = &result {
                errors.push(e.to_string())
            }
            let _=self.record(json!({"event":"restore_host_rx_stop","ok":result.is_ok(),"error":result.err().map(|e|e.to_string())}));
        }
        if let Some((ts, original_packet_word)) = self.transfer_parameters {
            for (address, value) in [(ts, original_packet_word & 0xffff0000), (ts + 4, 0xff)] {
                let result = (|| -> Result<()> {
                    self.checked_generation()?;
                    ensure!(camera_stopped, "TS stop unconfirmed; release parameters withheld");
                    self.transport.write(address, value)?;
                    ensure!(self.read(address)? == value, "TS release readback mismatch");
                    Ok(())
                })();
                if let Err(e) = &result { errors.push(format!("{e:#}")); }
                let _=self.record(json!({"event":"release_transfer_parameter","address":format!("0x{address:012x}"),"value":value,"ok":result.is_ok(),"error":result.err().map(|e|format!("{e:#}"))}));
            }
        }
        let saved = std::mem::take(&mut self.saved);
        for (address, value) in saved.into_iter().rev() {
            if self.transfer_parameters.is_some_and(|(ts, _)| address == ts || address == ts + 4) { continue; }
            let result = if self.checked_generation().is_ok() && camera_stopped {
                self.transport.write(address, value).and_then(|_| {
                    ensure!(
                        self.transport.read(address)? == value,
                        "restore readback mismatch"
                    );
                    Ok(())
                })
            } else {
                Err(anyhow::anyhow!("register restore skipped: topology or transfer stop unconfirmed"))
            };
            if let Err(e) = &result {
                errors.push(e.to_string())
            }
            let _=self.record(json!({"event":"restore_register","address":format!("0x{address:012x}"),"value":value,"ok":result.is_ok(),"error":result.err().map(|e|e.to_string())}));
        }
        self.log.sync_all()?;
        ensure!(
            errors.is_empty(),
            "cleanup incomplete: {}",
            errors.join("; ")
        );
        Ok(())
    }
}
impl<T: Transport> Drop for Session<'_, T> {
    fn drop(&mut self) {
        let _ = self.cleanup();
    }
}

fn create_new(path: &Path) -> Result<File> {
    OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path)
        .with_context(|| {
            format!(
                "create {} (capture files are never overwritten)",
                path.display()
            )
        })
}
fn save_json(path: &Path, value: &Value) -> Result<()> {
    let mut f = File::create(path)?;
    serde_json::to_writer_pretty(&mut f, value)?;
    f.write_all(b"\n")?;
    f.sync_all()?;
    Ok(())
}

fn configure_image<T: Transport>(session: &mut Session<'_, T>, device: &Device, iso: u32) -> Result<()> {
    let ts = device.base("TSCSR")?;
    let is = device.base("ISCSR")?;
    let cs = device.base("CSCSR")?;
    let caps = device
        .capabilities
        .as_ref()
        .context("missing checked capabilities")?;
    ensure!(
        session.read(ts + 8)? == 0,
        "camera transfer already enabled; refusing concurrent capture"
    );
    ensure!(device.iso_values.contains(&iso), "ISO outside this camera capture profile");
    // Recheck mutable geometry and capability words at capture time.
    ensure!(
        session.read(cs + 0x44)? == caps.cap44 && session.read(cs + 0x48)? == caps.cap48,
        "capabilities changed since probe"
    );
    ensure!(
        session.read(cs + 4)? & 0xffff == caps.raw_width
            && session.read(cs + 8)? & 0xffff == caps.raw_height
            && session.read(cs + 0x38)? == 0x4000,
        "sensor geometry/format changed since probe"
    );
    ensure!(
        session.read(cs + 0x30)? & 0xffff == caps.base_iso,
        "base ISO changed since probe"
    );
    for (offset, value) in [
        (0x104, 1),
        (0x108, 0),
        (0x10c, caps.raw_width-1),
        (0x110, 0),
        (0x114, caps.raw_height-1),
        (0x200, 0),
    ] {
        if offset==0x200 && caps.cap44&(1<<8)==0 {continue;}
        let old = session.read(is + offset)?;
        let new = if offset == 0x200 {
            value
        } else {
            (old & 0xffff0000) | value
        };
        session.save_write(is + offset, new)?;
    }
    refresh_frame_normal_mode(session, device)?;
    let gain = session.read(is + 0x12c)?;
    ensure!(gain & 0xffff <= 1, "unknown gain state");
    let option=device.features.as_ref().context("missing ISO plan")?.iso.options.iter().find(|o|o.iso==iso&&o.usable).context("ISO plan unavailable")?;
    let wanted_gain = option.register_value(gain)?;
    session.save_write(is + 0x12c, wanted_gain)?;
    session.record(json!({"event":"image_configuration_ready","scope":"capture-session","iso":iso}))?;
    Ok(())
}

// Native Legacy PrepareImage calls the gain setter for every frame,
// even when ISO is unchanged (FUN_1024e700 -> FUN_10231060).
// Geometry, IS104 and seed retain listener scope; its original gain is already
// saved by configure_image, so do not push another restore per frame here.
// Legacy PrepareImage also invokes CameraMode before Gain when the mode
// capability mask is nonzero (FUN_1024e700 -> FUN_102308b0 -> IS208).
// Restore that same-value Normal preparation for the implemented H25 route.
// Preserve an explicit non-Normal setting; this is not a general power setter.
fn refresh_frame_normal_mode<T: Transport>(session: &mut Session<'_, T>, device: &Device) -> Result<()> {
    let caps = device.capabilities.as_ref().context("missing capabilities")?;
    let mode_capable = caps.cap44 & ((1 << 26) | (1 << 31)) != 0 || caps.cap48 & 3 != 0;
    if device.model_id != Some(0x50) || !mode_capable { return Ok(()); }
    ensure!(session.read(device.base("TSCSR")? + 8)? == 0,
            "frame mode preparation requires disabled transfer");
    let address = device.base("ISCSR")? + 0x208;
    let mode = session.read(address)?;
    if mode != 0 {
        return session.record(json!({"event":"frame_mode_preserved","mode":mode,
            "reason":"non-Normal mode is preserved; automatic mode selection is not implemented"}));
    }
    session.checked_generation()?;
    session.transport.write(address, 0)?;
    ensure!(session.read(address)? == 0, "frame Normal mode preparation readback mismatch");
    session.record(json!({"event":"frame_normal_mode_prepared","address":format!("0x{address:012x}"),
        "value":0,"same_value_write":true,"transfer_enabled":false}))
}

fn refresh_frame_gain<T: Transport>(session: &mut Session<'_, T>, device: &Device, iso: u32) -> Result<()> {
    refresh_frame_normal_mode(session, device)?;
    if device.capabilities.as_ref().context("missing capabilities")?.cap44 & (1 << 17) == 0 {
        return Ok(());
    }
    ensure!(session.read(device.base("TSCSR")? + 8)? == 0,
            "frame gain preparation requires disabled transfer");
    let address = device.base("ISCSR")? + 0x12c;
    let previous = session.read(address)?;
    let option = device.features.as_ref().context("missing ISO plan")?.iso.options.iter()
        .find(|o| o.iso == iso && o.usable).context("ISO plan unavailable")?;
    let value = option.register_value(previous)?;
    session.checked_generation()?;
    session.transport.write(address, value)?;
    ensure!(session.read(address)? == value, "frame gain preparation readback mismatch");
    session.record(json!({"event":"frame_gain_prepared","iso":iso,
        "address":format!("0x{address:012x}"),"previous":previous,"value":value,
        "same_value_write":previous==value,"transfer_enabled":false}))?;
    Ok(())
}

fn configure_transfer<T: Transport>(session: &mut Session<'_, T>, device: &Device, dark:bool,
                                      packet_bytes: usize) -> Result<u32> {
    let ts = device.base("TSCSR")?;
    let cs = device.base("CSCSR")?;
    ensure!(session.read(ts + 8)? == 0, "camera transfer already enabled; refusing concurrent capture");
    let counter_before = session.read(cs + 0x60)?;
    let transfer = session.read(cs + 0x6c)?;
    ensure!(transfer & 0xff_ffff >= 2048, "packet capacity changed");
    ensure!(transfer&0xffffff>=packet_bytes as u32,"packet capacity changed since discovery");
    ensure!(transfer>>24>=if device.capture_header_bytes()?==4{2}else{1},"bus speed capability changed since discovery");
    let header_bytes=device.capture_header_bytes()?;
    let image_packets=device.capture_sensor_bytes()?.div_ceil(packet_bytes-header_bytes) as u32;
    let receive_slots=image_packets+if header_bytes==4{256}else{0};
    let speed = (if header_bytes==4{2}else{1}).min(transfer >> 24);
    session.rx_attempted = true;
    let channel = session.transport.rx_start(packet_bytes as u32, receive_slots, speed)?;
    ensure!(channel < 64, "IRM returned invalid channel");
    session.checked_generation()?;
    session.record(json!({"event":"host_rx_ready","channel":channel,"packet_bytes":packet_bytes,"packets":image_packets,"receive_slots":receive_slots,"header_bytes":header_bytes,"speed_enum":speed}))?;
    let ts0 = session.read(ts)?;
    session.transfer_parameters = Some((ts, ts0));
    session.save_write(ts, (ts0 & 0xffff0000) | packet_bytes as u32)?;
    session.save_write(ts + 4, channel | (speed << 16))?;
    session.enable_attempted = true;
    // Encoded native ID f8380008 uses CSR group 0x38 = TSCSR, not CSCSR.
    let control=1 | if dark {0x8000 | if device.capabilities.as_ref().context("missing capabilities")?.cap44&(1<<28)!=0 {0x10000}else{0}}else{0};
    session.transport.write(ts + 8, control)?;
    ensure!(session.read(ts + 8)? == control, "TS enable readback mismatch");
    if header_bytes==4 {
        let before=session.read(ts+0x18)?;
        ensure!([0,0x10,0x20,0x30,0x40].contains(&before),"unknown pre-stream transfer state");
        session.transport.write(ts+0x10,0x81000000)?;
        let ack=session.read(ts+0x14)?;
        ensure!(ack==0,"H25 normal stream command rejected: 0x{ack:08x}");
        let state=session.read(ts+0x18)?;
        ensure!([0,0x10,0x20,0x30,0x40].contains(&state),"unknown post-stream transfer state");
        session.record(json!({"event":"normal_stream_start","command":"0x81000000","ack":ack,"status_before":before,"status_after":state}))?;
    }
    if dark {
        // Native BeginTransfer (0x81) precedes the low-16-bit command 5.
        // This is a command, not a persistent setting: replaying an old command
        // during cleanup could trigger another exposure and is intentionally avoided.
        let command=device.base("ISCSR")?+0x1fc;
        let old=session.read(command)?;
        session.transport.write(command,(old&0xffff0000)|5)?;
        session.record(json!({"event":"dark_capture_command","address":format!("0x{command:012x}"),"command":5,"ts_enable":control}))?;
    }
    Ok(counter_before)
}

fn write_frame(
    frame: &Frame,
    device: &Device,
    iso: u32,
    output: &Path,
    camera_status: Value,
    transport_sha256: &str,
    calibration: &CaptureCalibration,
) -> Result<Value> {
    let sensor = frame.sensor_le()?;
    let sensor_sha256 = format!("{:x}", Sha256::digest(&sensor));
    fs::write(output.join("sensor-u16le.bin"), sensor)?;
    fs::write(output.join("transport-trailing.bin"), frame.trailing())?;
    let mut meta = json!({"raw_width":3120,"raw_height":2060,"crop":[22,6,3072,2047],"cfa":"GBRG","serial":device.serial,"model":device.model,"model_id":66,"iso":iso,"white_level":65532,"black_correction":true,"live_bb01":true,"raw_file":"sensor-u16le.bin","guid":device.guid,"generation":device.generation,"packets":frame.packets,"wire_bytes":frame.wire.len(),"calibration_status":"unavailable for this serial","color_matrix":null});
    meta["captured_at_unix_ms"]=json!(std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_millis() as u64);
    meta["captured_at_source"]=json!("host after completed transfer; not a physical shutter-edge timestamp");
    if let Ok(zone)=std::env::var("PHASEONE_EXIF_TIMEZONE") {
        meta["captured_at_timezone"]=json!(zone);
    }
    if let Some(caps)=device.capabilities.as_ref(){meta["base_iso"]=json!(caps.base_iso);}
    meta["transport_trailing_file"]=json!("transport-trailing.bin");
    meta["transport_trailing_sha256"]=json!(format!("{:x}",Sha256::digest(frame.trailing())));
    if device.model_id==Some(0x50) {
        let profile:Value=serde_json::from_str(include_str!("../profiles/H25.json"))?;
        for key in ["raw_width","raw_height","crop","cfa","white_level","black_correction","color_matrix","color_matrix_scope","factory_daylight_wb","factory_daylight_wb_source","display_flip","display_rotation_clockwise_degrees"] {meta[key]=profile[key].clone();}
        meta["model_id"]=json!(0x50);meta["live_bb01"]=json!(false);
        meta["calibration_status"]=profile["color_matrix_scope"].clone();
        meta["source_calibration"]=json!(false);
        meta["packet_header_bytes"]=json!(4);
        meta["factory_active_area"]=json!([26,21,4096,5456]);
    }
    meta["wire_bytes"]=json!(frame.transport_bytes);
    meta["sensor_stream_bytes"]=json!(frame.wire.len());
    meta["image_packets"]=json!(frame.image_packets);
    meta["software_gain"]=json!(device.capture_software_gain(iso)?);
    meta["sensor_sha256"] = json!(sensor_sha256);
    meta["camera_status"] = camera_status;
    meta["wire_sha256"] = json!(transport_sha256);
    if device.serial.as_deref() == Some("BB010542") {
        let profile: Value = serde_json::from_str(include_str!("../profiles/BB010542.json"))?;
        meta["color_matrix"] = profile["color_matrix"].clone();
        meta["calibration_status"] =
            json!("BB010542 reference camera-to-ROMM/D50 matrix; approximate row black correction");
        meta["calibration_sha256"] = profile["calibration_sha256"].clone();
    }
    calibration.bind_metadata(device, &mut meta);
    save_json(&output.join("meta.json"), &meta)?;
    Ok(meta)
}

pub fn capture<T: Transport, F: FnMut(Value)>(
    transport: &mut T,
    device: &Device,
    iso: u32,
    output: &Path,
    timeout: Duration,
    emit: F,
) -> Result<Value> {
    capture_with_calibration(transport, device, iso, output, timeout, &CaptureCalibration::not_requested(), emit)
}

/// Calibration is prepared once before entering this function; no downloads or
/// cache I/O occur while the image receiver is active.
pub fn capture_with_calibration<T: Transport, F: FnMut(Value)>(
    transport: &mut T, device: &Device, iso: u32, output: &Path,
    timeout: Duration, calibration: &CaptureCalibration, emit: F,
) -> Result<Value> {
    capture_wait(transport, device, iso, output, timeout, false, true, calibration, None, false, emit)
}

/// Explicit one-shot diagnostic reproducing the native Legacy remote-request
/// event during first-frame waiting. It does not certify CCD activation and
/// cannot replace an external mechanical shutter opening.
pub fn capture_remote_once<T: Transport, F: FnMut(Value)>(
    transport: &mut T, device: &Device, iso: u32, output: &Path,
    timeout: Duration, calibration: &CaptureCalibration, emit: F,
) -> Result<Value> {
    capture_wait(transport, device, iso, output, timeout, false, true,
                 calibration, None, true, emit)
}

/// Opt-in native dark transfer, bound to one saved image. It does not join a
/// continuous session and never invents native cache temperature/time tolerances.
pub fn capture_dark<T:Transport,F:FnMut(Value)>(transport:&mut T,device:&Device,
    reference:&Value,output:&Path,timeout:Duration,emit:F)->Result<Value> {
    let request=crate::black_calibration::H25DarkRequest::from_metadata(reference)?;
    ensure!(device.model_id==Some(0x50) && device.serial.as_deref()==Some(request.serial.as_str())
        && device.guid==request.guid,"dark reference differs from the connected H25");
    capture_wait(transport,device,request.iso,output,timeout,false,true,
        &CaptureCalibration::not_requested(),Some(&request),false,emit)
}

fn capture_wait<T: Transport, F: FnMut(Value)>(
    transport: &mut T,
    device: &Device,
    iso: u32,
    output: &Path,
    timeout: Duration,
    wait_indefinitely: bool,
    configure_image_now: bool,
    calibration: &CaptureCalibration,
    dark: Option<&crate::black_calibration::H25DarkRequest>,
    remote: bool,
    mut emit: F,
) -> Result<Value> {
    device.require_supported()?;
    ensure!(!remote || (dark.is_none() && !wait_indefinitely && configure_image_now),
            "remote diagnostic requires one normal, independently configured capture");
    let mut remote_request = if remote {
        Some(crate::remote_capture::RemoteCaptureRequest::for_h25(device)?)
    } else { None };
    ensure!(
        device.iso_values.contains(&iso),
        "ISO outside this camera capture profile"
    );
    ensure!(
        timeout >= Duration::from_secs(1) && timeout <= Duration::from_secs(900),
        "timeout must be 1..900 seconds"
    );
    ensure!(
        transport.checked_generation()? == device.generation,
        "bus reset; rediscover before capture"
    );
    let packet_bytes = if device.model_id == Some(0x50) {
        match std::env::var("PHASEONE_H25_PACKET_BYTES").as_deref() {
            Ok("1024") => 1024,
            Ok("2048") => 2048,
            Ok("4096") | Err(std::env::VarError::NotPresent) => device.capture_packet_bytes()?,
            _ => bail!("H25 ISO packet size must be 1024, 2048 or 4096"),
        }
    } else if device.model_id == Some(0x42) {
        match std::env::var("PHASEONE_LIGHTPHASE_PACKET_BYTES").as_deref() {
            // Qualification mode for the VIA receiver. Keep the stock packet
            // size unless explicitly testing a shorter burst on this model.
            Ok("1024") => 1024,
            Ok("2048") | Err(std::env::VarError::NotPresent) => device.capture_packet_bytes()?,
            _ => bail!("LightPhase ISO packet size must be 1024 or 2048"),
        }
    } else {
        device.capture_packet_bytes()?
    };
    fs::create_dir_all(output)?;
    // Claim capture.json before any camera mutation, so a previous result is never overwritten.
    let marker = create_new(&output.join("capture.json"))?;
    drop(marker);
    let mut wire = create_new(&output.join("iso-full.bin"))?;
    let mut packets = BufWriter::new(create_new(&output.join("packets.jsonl"))?);
    let log = create_new(&output.join("restore.jsonl"))?;
    let ts = device.base("TSCSR")?;
    let mut session = Session {
        transport,
        generation: device.generation,
        saved: Vec::new(),
        ts_enable: ts + 8,
        transfer_parameters: None,
        rx_attempted: false,
        enable_attempted: false,
        closed: false,
        log,
    };
    let header_bytes=device.capture_header_bytes()?;
    let sensor_bytes = device.capture_sensor_bytes()?;
    let mut frame = Frame::with_header(sensor_bytes, packet_bytes, device.generation,header_bytes)?;
    // Hold the bounded diagnostic stream in RAM while OHCI owns the receive
    // queue. The photo volume and JSON writer must not stall packet draining.
    let image_packets = sensor_bytes.div_ceil(packet_bytes - header_bytes);
    let mut packet_log = Vec::with_capacity(image_packets);
    let mut observed_wire = Vec::with_capacity(image_packets * packet_bytes);
    let mut report = json!({"complete":false,"device":device,"requested_iso":iso,"image_configuration_scope":if configure_image_now{"frame"}else{"listener"},"validation_scope":"transport lengths and register readbacks; scene verification is separate","frame_boundary":"first packet after arming; firmware frame marker is not established","wakeup":"external physical wake/shutter; no software wake command sent"});
    if let Some(request)=dark {
        report["frame_kind"]=json!("dark");report["dark_reference"]=json!(request);
        report["wakeup"]=json!("explicit internal dark command5; no external shutter requested");
    }
    if remote {
        report["trigger_mode"] = json!("c1-legacy-remote-request-once");
        report["ccd_activation_verified"] = json!(false);
        report["wakeup"] = json!("explicit native software capture request4; mechanical shutter remains external");
    }
    let result = (|| -> Result<Value> {
        if remote {
            wait_before_arm(&mut session, device, DEFAULT_REARM_DELAY, 0, &mut emit)?;
        }
        if configure_image_now {
            configure_image(&mut session, device, iso)?;
        }
        if let Some(request)=dark {
            let step=session.read(device.base("CSCSR")?+0x20)?&0xffff;
            let ticks=request.integration_ticks(step)?;
            let integration=device.base("ISCSR")?+0x100;
            let old=session.read(integration)?;
            session.save_write(integration,(old&0xffff0000)|ticks)?;
            session.record(json!({"event":"dark_integration_ready","request":request,"step_microseconds":step,"ticks":ticks}))?;
        }
        let counter_before = configure_transfer(&mut session, device, dark.is_some(), packet_bytes)?;
        report["counter_before"] = json!(counter_before);
        emit(
            json!({"event":"armed","device":device.device,"guid":device.guid,"iso":iso,"output":output,"dark_transfer":dark.is_some(),"external_trigger_required":dark.is_none(),"software_wake_sent":false,"software_remote_request_pending":remote}),
        );
        let start = Instant::now();
        let mut first_packet_at: Option<Instant> = None;
        let mut trace_signals = wait_indefinitely && std::env::var("PHASEONE_CAPTURE_TRACE_SIGNALS").ok().as_deref() == Some("1");
        let mut sampled_at = Instant::now();
        let mut previous_signals = None;
        let mut last_packet_at = None;
        let mut maximum_packet_gap_ms = 0;
        let mut observed_payload = false;
        loop {
            ensure!(
                !CANCELLED.load(Ordering::Relaxed),
                "capture cancelled by signal"
            );
            ensure!(
                if wait_indefinitely {
                    first_packet_at.is_none_or(|first| first.elapsed() < timeout)
                } else {
                    start.elapsed() < timeout
                },
                "capture timed out before a complete frame"
            );
            session.checked_generation()?;
            if let Some(packet) = session.transport.rx_next(packet_bytes, 100)? {
                observed_payload |= !packet.payload.is_empty();
                if first_packet_at.is_none() && !packet.payload.is_empty() && (header_bytes==0 || packet.payload.first()==Some(&0x40)) {
                    let now = Instant::now();
                    first_packet_at = Some(now);
                    session.record(json!({"event":"first_iso_payload","armed_elapsed_ms":start.elapsed().as_millis() as u64,"counter_before":counter_before}))?;
                    emit(json!({"event":"receiving","output":output,"armed_elapsed_ms":start.elapsed().as_millis() as u64}));
                }
                if !packet.payload.is_empty() {
                    let now = Instant::now();
                    if let Some(previous) = last_packet_at {
                        maximum_packet_gap_ms = maximum_packet_gap_ms.max(now.duration_since(previous).as_millis() as u64);
                    }
                    last_packet_at = Some(now);
                }
                // Keep the exact bytes and metadata even if frame validation rejects them.
                packet_log.push((observed_wire.len(), packet.meta));
                observed_wire.extend_from_slice(&packet.payload);
                session.checked_generation()?;
                if wait_indefinitely
                    && frame.wire.is_empty()
                    && !packet.payload.is_empty()
                    && device.serial.as_deref() == Some("BB010542")
                {
                    ensure!(
                        packet.payload.starts_with(&[0xfe, 0xfe]),
                        "known BB01 frame alignment prefix missing; refusing shifted RAW"
                    );
                }
                if frame.push(&packet)? {
                    break;
                }
            } else if trace_signals && first_packet_at.is_none() && sampled_at.elapsed() >= Duration::from_millis(500) {
                // Observed words only: these bits are not identified shutter or
                // wake events. Opt-in tracing must not manufacture a ready bit.
                let cs = device.base("CSCSR")?;
                let is = device.base("ISCSR")?;
                let sample = (|| -> Result<[u32; 3]> {
                    Ok([session.read(cs + 0x60)?, session.read(is + 8)?, session.read(is + 0x0c)?])
                })();
                match sample {
                    Ok(words) => if previous_signals != Some(words) {
                        let event = json!({"event":"waiting_signal_words","armed_elapsed_ms":start.elapsed().as_millis() as u64,"image_counter":words[0],"input_signals":words[1],"integration_ticks":words[2],"meaning":"raw read-only words; physical trigger edges are not established"});
                        session.record(event.clone())?;
                        emit(event);
                        previous_signals = Some(words);
                    },
                    Err(error) => {
                        // Diagnostic reads must never tear down an otherwise
                        // live ISO receiver while the CCD may be exposing.
                        // Stop diagnostics after one failure. The next normal
                        // generation/RX check still aborts a real bus reset.
                        trace_signals = false;
                        let event = json!({"event":"waiting_signal_diagnostic_disabled",
                            "armed_elapsed_ms":start.elapsed().as_millis() as u64,
                            "error":format!("{error:#}"),"host_receiver_kept_running":true});
                        session.record(event.clone())?;
                        emit(event);
                    }
                }
                sampled_at = Instant::now();
            } else if !observed_payload && start.elapsed() >= Duration::from_secs(1) {
                if let Some(request) = remote_request.as_mut().filter(|r| !r.attempted()) {
                    // Native consumes a pending ShutterRelease event while waiting
                    // for the first frame, after BeginTransfer. Do not trigger a
                    // second frame if any external payload has already arrived.
                    let result = request.send(session.transport);
                    if let Some(attempt) = request.attempt_record() {
                        let event = json!({"event":"native_remote_capture_request",
                            "armed_elapsed_ms":start.elapsed().as_millis() as u64,
                            "request":attempt,"retry_permitted":false});
                        session.record(event.clone())?;
                        emit(event);
                    }
                    result?;
                }
            }
        }
        report["host_receive_timing"] = json!({"first_payload_after_armed_ms":first_packet_at.map(|t|t.duration_since(start).as_millis() as u64),"last_payload_after_armed_ms":last_packet_at.map(|t|t.duration_since(start).as_millis() as u64),"maximum_observed_payload_gap_ms":maximum_packet_gap_ms,"meaning":"host observation timestamps, not physical shutter-edge timestamps"});
        if header_bytes==4 {
            let deadline=Instant::now()+Duration::from_secs(10);
            loop {
                let status=session.read(ts+0x18)?;
                ensure!([0,0x10,0x20,0x30,0x40].contains(&status),"unknown H25 transfer state 0x{status:x}");
                if status==0x30 {break;}
                ensure!(!CANCELLED.load(Ordering::Relaxed),"capture cancelled while awaiting transfer completion");
                ensure!(Instant::now()<deadline,"H25 transfer completion timeout: status 0x{status:x}");
                std::thread::sleep(Duration::from_millis(10));
            }
            session.record(json!({"event":"transfer_status_complete","status":0x30}))?;
        }
        let camera_status = crate::device::status(session.transport, device)?;
        if let Some(request)=dark {
            ensure!(camera_status["exposure_microseconds"].as_u64()==Some(u64::from(request.exposure_microseconds)),"received dark integration differs from selected image");
        }
        report["counter_after"] = camera_status["registers"]["image_counter"].clone();
        if wait_indefinitely || remote {
            ensure!(
                camera_status["registers"]["image_counter"].as_u64()
                    != Some(u64::from(counter_before)),
                "no new exposure counter; refusing non-photo readout"
            );
        }
        session.record(json!({"event":"post_frame_status","status":camera_status}))?;
        Ok(camera_status)
    })();
    // The DMA queue is full once this frame is received. Disable the camera
    // before hashing/writing the RAW or waiting for storage: otherwise a second
    // physical exposure can start while TS says ready but there are no RX slots.
    // Original Legacy finalizes transport before handing the image downstream.
    let cleanup = session.cleanup();
    let wire_hash = format!("{:x}", Sha256::digest(&observed_wire));
    let archived = (|| -> Result<()> {
        wire.write_all(&observed_wire)?;
        for (offset, meta) in packet_log {
            serde_json::to_writer(&mut packets, &json!({"wire_offset":offset,"meta":meta}))?;
            packets.write_all(b"\n")?;
        }
        packets.flush()?;
        wire.sync_all()?;
        packets.get_ref().sync_all()?;
        Ok(())
    })();
    drop(observed_wire);
    if let Err(error) = &archived {
        report["transport_archive_error"] = json!(format!("{error:#}"));
    }
    if let Some(request) = &remote_request {
        report["remote_capture_attempt"] = json!(request.attempt_record());
        report["software_remote_request_attempted"] = json!(request.attempted());
        report["software_remote_request_skipped"] = json!(!request.attempted());
    }
    let result = result.and_then(|camera_status| {
        ensure!(cleanup.is_ok(), "receiver cleanup failed before RAW save: {:?}", cleanup.as_ref().err());
        archived?;
        let mut meta=write_frame(&frame, device, iso, output, camera_status,&wire_hash,calibration)?;
        if let Some(request)=dark {
            meta["frame_kind"]=json!("dark");meta["dark_reference"]=json!(request);
            meta["dark_capture_protocol"]=json!("TSCSR08 dark/optional HostCapture; BeginTransfer81; ISCSR1fc command5");
            save_json(&output.join("meta.json"),&meta)?;
        }
        if remote {
            meta["trigger_mode"] = report["trigger_mode"].clone();
            meta["remote_capture_attempt"] = report["remote_capture_attempt"].clone();
            meta["ccd_activation_verified"] = json!(false);
            save_json(&output.join("meta.json"), &meta)?;
        }
        Ok(meta)
    });
    report["accepted_bytes"] = json!(frame.transport_bytes);
    report["sensor_stream_bytes"] = json!(frame.wire.len());
    report["image_packets"] = json!(frame.image_packets);
    report["packet_header_bytes"] = json!(header_bytes);
    report["accepted_packets"] = json!(frame.packets);
    report["wire_sha256"] = json!(wire_hash);
    report["cleanup_ok"] = json!(cleanup.is_ok());
    if let Err(e) = &cleanup {
        report["cleanup_error"] = json!(format!("{e:#}"));
    }
    match result {
        Ok(meta) => {
            report["complete"] = json!(cleanup.is_ok());
            report["meta"] = meta;
            save_json(&output.join("capture.json"), &report)?;
            cleanup?;
            Ok(
                json!({"event":"complete","output":output,"meta":output.join("meta.json"),"raw":output.join("sensor-u16le.bin"),"iso":iso,"wire_bytes":frame.wire.len(),"packets":frame.packets}),
            )
        }
        Err(e) => {
            report["error"] = json!(format!("{e:#}"));
            save_json(&output.join("capture.json"), &report)?;
            bail!(
                "{e:#}; partial transport and restore log saved to {}",
                output.display()
            )
        }
    }
}


/// Resident receiver using the validated per-exposure transfer handshake.
/// Idle waits indefinitely; reception and development are independent processes.
pub fn listen<T: Transport, F: FnMut(Value)>(
    transport: &mut T,
    device: &Device,
    iso: u32,
    output: &Path,
    frame_timeout: Duration,
    max_frames: u64,
    emit: F,
) -> Result<Value> {
    listen_with_rearm_delay(transport, device, iso, output, frame_timeout, max_frames, DEFAULT_REARM_DELAY, emit)
}

pub fn listen_with_rearm_delay<T: Transport, F: FnMut(Value)>(
    transport: &mut T,
    device: &Device,
    iso: u32,
    output: &Path,
    frame_timeout: Duration,
    max_frames: u64,
    rearm_delay: Duration,
    emit: F,
) -> Result<Value> {
    listen_with_calibration(transport, device, iso, output, frame_timeout, max_frames,
        rearm_delay, &CaptureCalibration::not_requested(), emit)
}

// Use the same quiet interval at listener entry and between complete frames.
// A new process must not bypass the cooldown after pause/recovery/reconnect.
fn wait_before_arm<T: Transport, F: FnMut(Value)>(
    session: &mut Session<'_, T>, device: &Device, delay: Duration,
    frames: u64, emit: &mut F,
) -> Result<()> {
    if delay.is_zero() { return Ok(()); }
    ensure!(session.read(session.ts_enable)? == 0,
            "transfer must be disabled before arm delay");
    let start = Instant::now();
    let mut last_seconds = None;
    let initial = frames == 0;
    session.record(json!({"event":"rearm_delay_started","after_sequence":frames,
        "delay_ms":delay.as_millis() as u64,"initial_arm":initial,"receiver_still_armed":false}))?;
    while start.elapsed() < delay && !CANCELLED.load(Ordering::Relaxed) {
        if session.transport.checked_generation()? != device.generation { break; }
        let remaining = delay.saturating_sub(start.elapsed());
        let seconds = (remaining.as_millis() as u64).div_ceil(1000);
        if last_seconds != Some(seconds) {
            emit(json!({"event":"rearm_delay","continuous":true,"after_sequence":frames,
                "next_sequence":frames+1,"delay_ms":delay.as_millis() as u64,
                "remaining_ms":remaining.as_millis() as u64,"initial_arm":initial,
                "receiver_still_armed":false}));
            last_seconds = Some(seconds);
        }
        std::thread::sleep(remaining.min(Duration::from_millis(25)));
    }
    let generation_changed = session.transport.checked_generation()? != device.generation;
    session.record(json!({"event":"rearm_delay_finished","after_sequence":frames,
        "elapsed_ms":start.elapsed().as_millis() as u64,"initial_arm":initial,
        "cancelled":CANCELLED.load(Ordering::Relaxed),"generation_changed":generation_changed}))?;
    ensure!(!generation_changed,"bus reset during arm delay; rediscover before capture");
    Ok(())
}

pub fn listen_with_calibration<T: Transport, F: FnMut(Value)>(
    transport: &mut T, device: &Device, iso: u32, output: &Path,
    frame_timeout: Duration, max_frames: u64, rearm_delay: Duration,
    calibration: &CaptureCalibration, mut emit: F,
) -> Result<Value> {
    device.require_supported()?;
    ensure!(frame_timeout >= Duration::from_secs(1) && frame_timeout <= Duration::from_secs(900), "timeout must be 1..900 seconds");
    ensure!(rearm_delay <= Duration::from_secs(60), "rearm delay must be 0..60000 milliseconds");
    ensure!(transport.checked_generation()? == device.generation, "bus reset; rediscover before capture");
    fs::create_dir_all(output)?;
    drop(create_new(&output.join("session.json"))?);
    let mut frames = 0u64;
    let mut last_cleanup = true;
    let mut failure = None;
    // Native Legacy initializes sensor geometry once, outside its per-image
    // capture thread. Retain image/gain/seed settings across frames and restore
    // them only when this listener exits, including errors and unwinding.
    let mut image_session = Session {
        transport,
        generation: device.generation,
        saved: Vec::new(),
        ts_enable: device.base("TSCSR")? + 8,
        transfer_parameters: None,
        rx_attempted: false,
        enable_attempted: false,
        closed: false,
        log: create_new(&output.join("session-restore.jsonl"))?,
    };
    if !CANCELLED.load(Ordering::Relaxed) {
        if let Err(error) = wait_before_arm(&mut image_session, device, rearm_delay, 0, &mut emit) {
            failure = Some(format!("initial arm delay failed: {error:#}"));
        }
    }
    if failure.is_none() && !CANCELLED.load(Ordering::Relaxed) {
        if let Err(error) = configure_image(&mut image_session, device, iso) {
            failure = Some(format!("image configuration failed: {error:#}"));
        }
    }
    while failure.is_none() && !CANCELLED.load(Ordering::Relaxed) && (max_frames == 0 || frames < max_frames) {
        if frames > 0 {
            if let Err(error) = wait_before_arm(&mut image_session, device, rearm_delay, frames, &mut emit) {
                failure = Some(format!("{error:#}"));
                break;
            }
            if CANCELLED.load(Ordering::Relaxed) { break; }
            if let Err(error) = refresh_frame_gain(&mut image_session, device, iso) {
                failure = Some(format!("per-frame gain preparation failed: {error:#}"));
                break;
            }
        }
        let path = output.join(format!("frame-{:06}", frames + 1));
        let result = capture_wait(
            image_session.transport,
            device,
            iso,
            &path,
            frame_timeout,
            true,
            false,
            calibration,
            None,
            false,
            |mut event| {
                event["continuous"] = json!(true);
                event["sequence"] = json!(frames + 1);
                if event["event"] == "armed" {
                    event["idle_timeout"] = Value::Null;
                }
                emit(event);
            },
        );
        let report: Option<Value> = fs::read(path.join("capture.json"))
            .ok()
            .and_then(|b| serde_json::from_slice(&b).ok());
        last_cleanup = report
            .as_ref()
            .and_then(|r| r["cleanup_ok"].as_bool())
            .unwrap_or(false);
        match result {
            Ok(mut event) => {
                frames += 1;
                let meta_path = path.join("meta.json");
                let mut meta: Value = serde_json::from_slice(&fs::read(&meta_path)?)?;
                meta["continuous_sequence"] = json!(frames);
                meta["session_report"] = json!("../session.json");
                save_json(&meta_path, &meta)?;
                event["event"] = json!("frame_complete");
                event["sequence"] = json!(frames);
                event["continuous"] = json!(true);
                event["receiver_still_armed"] = json!(false);
                event["rearming"] = json!(max_frames == 0 || frames < max_frames);
                event["rearm_delay_ms"] = json!(rearm_delay.as_millis() as u64);
                emit(event);
            }
            Err(error) => {
                if !CANCELLED.load(Ordering::Relaxed) {
                    failure = Some(format!("{error:#}"));
                }
                break;
            }
        }
    }
    let image_cleanup = image_session.cleanup();
    last_cleanup &= image_cleanup.is_ok();
    let image_cleanup_error = image_cleanup.err().map(|e| format!("{e:#}"));
    let report = json!({"event":"stopped","continuous":true,"frames":frames,"cleanup_ok":last_cleanup,"image_cleanup_error":image_cleanup_error,"reason":if failure.is_some(){"error"}else if CANCELLED.load(Ordering::Relaxed){"cancelled"}else{"frame_limit"},"error":failure,"rearm_delay_ms":rearm_delay.as_millis() as u64,"mode":"single-frame transfer handshake; sensor settings held for listener lifetime; delayed automatic rearm; independent GPU development"});
    save_json(&output.join("session.json"), &report)?;
    if let Some(error) = failure {
        if !last_cleanup {
            bail!("{error}; receiver cleanup incomplete; see per-frame restore logs");
        }
        bail!("{error}");
    }
    ensure!(
        last_cleanup,
        "receiver cleanup failed; see per-frame restore logs"
    );
    Ok(report)
}
