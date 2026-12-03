//! Camera policy from this restart's CaptureCore evidence only.
use crate::{catalog, connection::{self, RegisterIo, ExposureIso}, policy::{self, CapturePolicy, IsoPlan}, protocol::Descriptor, rom::Rom, Device};
use anyhow::{ensure, Context, Result};
use serde::Serialize;
use serde_json::{json, Value};
use std::{
    collections::BTreeMap,
    fs::{File, OpenOptions},
    io::Write,
    path::Path,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

const CSR_TIMEOUT: Duration = Duration::from_secs(3);

/// Fresh PowerMode property mask (0x6), independent of latency bit 0x8.
pub fn supported_mode_bits(cap1: u32, cap2: u32) -> u32 {
    u32::from(cap1 & (1 << 26) != 0)
        | (u32::from(cap1 & (1 << 31) != 0) << 1)
        | (u32::from(cap2 & 1 != 0) << 2)
        | (u32::from(cap2 & 2 != 0) << 3)
}
pub fn power_mode_value(current: u32, selected: u32, cap1: u32, cap2: u32) -> Result<u32> {
    ensure!(
        [0, 2, 4].contains(&selected),
        "not a native PowerMode value"
    );
    let supported = supported_mode_bits(cap1, cap2);
    ensure!(
        supported & 6 != 0,
        "PowerMode is unavailable on this camera"
    );
    let new = (current & !6) | selected;
    ensure!(
        new & !supported == 0,
        "selected mode includes unsupported capability bits"
    );
    Ok(new)
}

pub struct Journal {
    file: File,
    start: Instant,
}
impl Journal {
    pub fn create(out: &Path) -> Result<Self> {
        Ok(Self {
            file: OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(out.join("control.jsonl"))?,
            start: Instant::now(),
        })
    }
    pub fn record(&mut self, event: &str, data: Value) -> Result<()> {
        let row = json!({"event":event,"elapsed_us":self.start.elapsed().as_micros(),
            "unix_ms":SystemTime::now().duration_since(UNIX_EPOCH)?.as_millis(),"data":data});
        writeln!(self.file, "{row}")?;
        self.file.flush()?;
        println!("{row}");
        Ok(())
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct CameraFacts {
    pub guid: String,
    pub model_code: u32,
    pub model: Option<catalog::Model>,
    pub policy: CapturePolicy,
    pub generation: u32,
    pub csr_bases: BTreeMap<u8, u64>,
    pub primary_capabilities: u32,
    pub secondary_capabilities: u32,
    pub enhanced_agent: bool,
    pub width: u32,
    pub height: u32,
    pub color_depth_word: u32,
    pub bytes_per_sample: u32,
    pub sensor_bytes: u64,
    pub base_iso: u32,
    pub direct_iso_bitmap: Option<u32>,
    pub geometry_requires_selector: bool,
    pub deferred_connection_features: bool,
    pub private_packet_header: bool,
    pub camera_mode: Option<u32>,
}

pub struct Camera {
    pub device: Device,
    pub facts: CameraFacts,
    pub journal: Journal,
    prefix_connected: bool,
    host_present_attempted: bool,
    host_capacity_attempted: bool,
    selector_attempted: bool,
    clock: Instant,
}
impl RegisterIo for Camera {
    fn read_register(&mut self, descriptor: u32)->Result<u32>{self.read(descriptor)}
    fn write_register(&mut self, descriptor:u32,value:u32)->Result<()>{self.write(descriptor,value)}
    fn elapsed(&self)->Duration{self.clock.elapsed()}
    fn sleep(&mut self, duration:Duration){std::thread::sleep(duration);}
}
impl Camera {
    pub fn identify(device: Device, expected_guid: u64, journal: Journal) -> Result<Self> {
        ensure!(
            device.info.rom.identity.guid == expected_guid,
            "exact GUID mismatch"
        );
        let (model, bases) = phase_one_groups(&device.info.rom)?;
        let generation = device.info.bus.generation;
        device.check_generation()?;
        let facts = CameraFacts {
            guid: format!("{expected_guid:016x}"),
            model_code: model,
            model: catalog::lookup(model).cloned(),
            policy: CapturePolicy::from_live(model, 0, 0),
            generation,
            csr_bases: bases,
            primary_capabilities: 0,
            secondary_capabilities: 0,
            enhanced_agent: false,
            width: 0,
            height: 0,
            color_depth_word: 0,
            bytes_per_sample: 0,
            sensor_bytes: 0,
            base_iso: 0,
            direct_iso_bitmap: None,
            geometry_requires_selector: false,
            deferred_connection_features: false,
            private_packet_header: false,
            camera_mode: None,
        };
        let mut camera = Self {
            device,
            facts,
            journal,
            prefix_connected:false,
            host_present_attempted:false,
            host_capacity_attempted:false,
            selector_attempted:false,
            clock:Instant::now(),
        };
        let cap1 = camera.read(0xf83a0044)?;
        let cap2 = camera.read(0xf83a0048)?;
        camera.facts.primary_capabilities = cap1;
        camera.facts.secondary_capabilities = cap2;
        camera.facts.enhanced_agent = cap2 & (1 << 8) != 0;
        camera.facts.private_packet_header = cap1 & (1 << 23) != 0;
        camera.facts.policy = CapturePolicy::from_live(model, cap1, cap2);
        camera.facts.geometry_requires_selector = cap2 & (1 << 12) != 0;
        camera.facts.deferred_connection_features = cap2 & ((1<<12)|(1<<2)) != 0;
        // A read-only probe must not silently select sensor mode 0. Identify
        // these devices without fabricating geometry; capture owns initialization.
        if camera.facts.deferred_connection_features || camera.facts.enhanced_agent {
            camera.journal.record("camera_identified", json!(camera.facts))?;
            return Ok(camera);
        }
        camera.refresh_geometry_and_settings()?;
        camera.journal.record("camera_identified", json!(camera.facts))?;
        Ok(camera)
    }
    fn refresh_geometry_and_settings(&mut self)->Result<()> {
        let cap1=self.facts.primary_capabilities;
        let cap2=self.facts.secondary_capabilities;
        let width = connection::sensor_read(self,cap2,0x783a0004)?;
        let height = connection::sensor_read(self,cap2,0x783a0008)?;
        let depth = self.read(0xf83a0038)?;
        let nonzero: Vec<_> = depth
            .to_le_bytes()
            .iter()
            .enumerate()
            .filter_map(|(i, &v)| if v != 0 { Some(i + 1) } else { None })
            .collect();
        ensure!(
            nonzero.len() == 1,
            "native color depth must have exactly one nonzero byte"
        );
        let bytes_per_sample = nonzero[0] as u32;
        let sensor_bytes = u64::from(width) * u64::from(height) * u64::from(bytes_per_sample);
        ensure!(
            width > 0 && height > 0 && sensor_bytes <= 512 * 1024 * 1024,
            "invalid/excessive live image geometry"
        );
        let base_iso = connection::sensor_read(self,cap2,0x783a0030)?;
        self.facts.width = width;
        self.facts.height = height;
        self.facts.color_depth_word = depth;
        self.facts.bytes_per_sample = bytes_per_sample;
        self.facts.sensor_bytes = sensor_bytes;
        self.facts.base_iso = base_iso;
        if cap1 & (1 << 14) != 0 {
            self.facts.direct_iso_bitmap = Some(connection::sensor_read(self,cap2,0xf83a0078)?);
        }
        if cap2 & (1 << 8) == 0 && (cap1 & ((1 << 26) | (1 << 31)) != 0 || cap2 & 3 != 0) {
            let raw = self.read(0xf8390208)?;
            self.facts.camera_mode = Some(if raw == u32::MAX { 0 } else { raw });
        }
        Ok(())
    }
    /// Only capture calls this; probe remains entirely read-only. The caller
    /// must disconnect_host on every error, including a partial HostPresent write.
    pub fn initialize_deferred_features(&mut self)->Result<()> {
        if !self.facts.deferred_connection_features { return Ok(()); }
        self.facts.policy.require_capture()?;
        ensure!(self.read(0xf8380008)?==0,"transfer already active before feature initialization");
        let secondary=self.facts.secondary_capabilities;
        connection::connect_prefix(self,secondary)?;
        self.prefix_connected=true;
        self.refresh_geometry_and_settings()?;
        self.journal.record("connection_features_initialized",json!(self.facts))?;
        Ok(())
    }
    pub fn direct_exposure_metadata(&mut self)->Result<ExposureIso> {
        let primary=self.facts.primary_capabilities;
        let secondary=self.facts.secondary_capabilities;
        connection::read_direct_exposure(self,primary,secondary)
    }
    pub fn read(&mut self, encoded: u32) -> Result<u32> {
        let d = Descriptor::decode(encoded)?;
        let address = d.address(&self.facts.csr_bases)?;
        let result = self.device.read_quadlet_be(address, CSR_TIMEOUT);
        self.journal.record(
            "csr_read",
            json!({"descriptor":format!("0x{encoded:08x}"),"address":format!("0x{address:012x}"),
            "word":result.as_ref().ok(),"error":result.as_ref().err().map(|e|format!("{e:#}"))}),
        )?;
        Ok(d.extract(result?))
    }
    pub fn write(&mut self, encoded: u32, value: u32) -> Result<()> {
        if encoded==0x38380024 && value==1 { self.host_present_attempted=true; }
        if encoded==0x78390150 && value>0 { self.host_capacity_attempted=true; }
        if encoded==0xf83902b4 { self.selector_attempted=true; }
        let d = Descriptor::decode(encoded)?;
        let address = d.address(&self.facts.csr_bases)?;
        let old = if d.width < 32 {
            Some(self.device.read_quadlet_be(address, CSR_TIMEOUT)?)
        } else {
            None
        };
        let word = d.merge(old.unwrap_or(0), value)?;
        self.journal.record(
            "csr_write_attempt",
            json!({"descriptor":format!("0x{encoded:08x}"),"address":format!("0x{address:012x}"),
            "previous_word":old,"value":value,"word":word}),
        )?;
        let result = self.device.write_quadlet_be(address, word, CSR_TIMEOUT);
        self.journal.record(
            "csr_write_result",
            json!({"address":format!("0x{address:012x}"),"acknowledged":result.is_ok(),
            "error":result.as_ref().err().map(|e|format!("{e:#}"))}),
        )?;
        result
    }
    /// Native Legacy HostConnect FUN_1024c380 geometry/host-presence boundary.
    /// Remaining initialization side effects are audited before CLI capture use.
    pub fn prepare_connection(&mut self) -> Result<()> {
        self.facts.policy.require_capture()?;
        ensure!(
            !self.facts.enhanced_agent,
            "Enhanced agent is not implemented in this finite Legacy backend"
        );
        ensure!(
            self.facts.bytes_per_sample == 2,
            "first RAW backend supports native two-byte sensor samples only"
        );
        ensure!(
            self.read(0xf8380008)? == 0,
            "transfer already enabled; refusing concurrent acquisition"
        );
        if !self.prefix_connected {
            let secondary=self.facts.secondary_capabilities;
            connection::connect_prefix(self,secondary)?;
            self.prefix_connected=true;
        }
        self.write(0x78390104, 1)?;
        for (d, v) in [
            (0x78390108, 0),
            (0x7839010c, self.facts.width - 1),
            (0x78390110, 0),
            (0x78390114, self.facts.height - 1),
        ] {
            self.write(d, v)?;
        }
        if self.facts.primary_capabilities & (1 << 8) != 0 {
            self.write(0xf8390200, 0)?;
        }
        if self.facts.primary_capabilities & (1 << 16) != 0 && !self.facts.policy.legacy_hardware_wb_supported {
            // This backend reserves capacity for exactly one finite image.
            self.write(0x78390150, 1)?;
        }
        Ok(())
    }
    /// Native HostConnect: after ISO/mode initialization, capacity then WB before calibration.
    /// No persisted C1 setting 0x67 exists here, so use the original model-row defaults.
    pub fn initialize_hardware_white_balance(&mut self) -> Result<()> {
        if !self.facts.policy.legacy_hardware_wb_supported { return Ok(()); }
        let values=catalog::lookup(self.facts.model_code).context("missing model WB defaults")?.factory_white_balance;
        if self.facts.primary_capabilities & (1<<16)!=0 { self.write(0x78390150,1)?; }
        let secondary=self.facts.secondary_capabilities;
        connection::write_legacy_white_balance(self,secondary,values)?;
        self.journal.record("hardware_white_balance_initialized",json!({"rgb":values,
            "source":"Capture One 9.0.1 model row floats +32/+36/+40; no cached setting 0x67",
            "registers":["IS+0x298","IS+0x29c","IS+0x2a0"],"scene_auto_white_balance":false}))?;
        Ok(())
    }
    /// Fresh Legacy ApplySettings: direct ISO when available, mode, then gain.
    pub fn prepare_iso50(&mut self) -> Result<()> {
        self.prepare_iso(50).map(|_| ())
    }
    pub fn iso_plan(&self, iso: u32) -> Result<IsoPlan> {
        policy::iso_plan(self.facts.model_code, self.facts.primary_capabilities,
            self.facts.base_iso, self.facts.direct_iso_bitmap, iso)
    }
    /// Apply direct ISO, current mode, then gain in the original order.
    /// ISO50 retains the previously verified write sequence exactly.
    pub fn prepare_iso(&mut self, iso: u32) -> Result<IsoPlan> {
        let mut plan = self.iso_plan(iso)?;
        let c1 = self.facts.primary_capabilities;
        let c2 = self.facts.secondary_capabilities;
        if plan.direct_iso {
            self.write(0x7839014c, iso)?;
        }
        if c1 & ((1 << 26) | (1 << 31)) != 0 || c2 & 3 != 0 {
            let mode = self
                .facts
                .camera_mode
                .context("mode-capable camera missing native current mode")?;
            let support = if c1 & (1 << 26) != 0 { 1 } else { 0 }
                | if c1 & (1 << 31) != 0 { 2 } else { 0 }
                | if c2 & 1 != 0 { 4 } else { 0 }
                | if c2 & 2 != 0 { 8 } else { 0 };
            ensure!(
                mode & !support == 0,
                "current mode uses unsupported feature bits"
            );
            self.write(0xf8390208, mode)?;
        }
        if self.facts.geometry_requires_selector {
            self.facts.base_iso=connection::sensor_read(self,c2,0x783a0030)?;
            plan=self.iso_plan(iso)?;
        }
        if let Some(gain) = plan.gain_selector {
            self.write(0x7839012c, gain)?;
        }
        self.journal.record(
            "image_prepared",
            json!({"iso":iso,"iso_plan":plan,"camera_mode_numeric_value":self.facts.camera_mode}),
        )?;
        Ok(plan)
    }
    pub fn configure_stream(&mut self, channel: u8, speed: u8, packet_bytes: u16) -> Result<()> {
        self.write(0x78380000, u32::from(packet_bytes))?;
        self.write(0xf8380004, u32::from(channel) | (u32::from(speed) << 16))
    }
    pub fn enable_transfer(&mut self) -> Result<()> {
        // Native ordinary external capture: no ShutterRelease/command4.
        self.write(0xf8380008, 1)?;
        if self.facts.private_packet_header {
            self.write(0xf8380010, 0x81000000)?;
            // Native FUN_10224200 reads ACK once: no invented busy loop.
            let ack = self.read(0xf8380014)?;
            ensure!(
                ack == 0,
                "camera stream command ACK is nonzero: {ack:#010x}"
            );
        }
        Ok(())
    }
    pub fn stop_camera(&mut self) -> Result<()> {
        self.write(0xf8380008, 0)?;
        std::thread::sleep(Duration::from_millis(100));
        self.device.check_generation()?;
        self.journal
            .record("camera_transport_disabled", json!({"settle_ms":100}))?;
        // Native ReleaseChannel neutralizes TS before host STOP/CloseChannel.
        self.configure_stream(0xff, 0, 0)
    }
    pub fn disconnect_host(&mut self) -> Result<()> {
        let mut errors=Vec::new();
        if self.host_capacity_attempted {
            if let Err(e)=self.write(0x78390150,0) {errors.push(format!("capacity: {e:#}"));}
            self.host_capacity_attempted=false;
        }
        if self.selector_attempted {
            if let Err(e)=self.write(0xf83902b4,0) {errors.push(format!("selector: {e:#}"));}
            self.selector_attempted=false;
        }
        if self.host_present_attempted {
            let secondary=self.facts.secondary_capabilities;
            if let Err(e)=connection::disconnect_prefix(self,secondary) {errors.push(format!("host present/storage: {e:#}"));}
            self.host_present_attempted=false;
        }
        self.prefix_connected=false;
        ensure!(errors.is_empty(),"{}",errors.join("; "));
        Ok(())
    }
    /// Explicit idle-only mode selection. The capture coordinator owns cleanup
    /// and restores the original decoded mode after disabling and stopping RX.
    pub fn select_camera_mode(&mut self, mode: u32) -> Result<()> {
        ensure!(
            self.read(0xf8380008)? == 0,
            "mode selection requires disabled camera transport"
        );
        let supported = supported_mode_bits(
            self.facts.primary_capabilities,
            self.facts.secondary_capabilities,
        );
        ensure!(
            supported != 0 && mode & !supported == 0,
            "unsupported CameraMode value"
        );
        self.write(0xf8390208, mode)?;
        ensure!(
            self.read(0xf8390208)? == mode,
            "CameraMode readback mismatch"
        );
        self.facts.camera_mode = Some(mode);
        self.journal
            .record("camera_mode_selected", json!({"mode":mode}))
    }
}

#[cfg(test)]
mod mode_tests {
    use super::*;
    #[test]
    fn h25_normal_and_ultra_low_are_supported_but_low_is_not() {
        assert_eq!(supported_mode_bits(0x1b82b6ff, 1), 4);
        assert_eq!(power_mode_value(0, 4, 0x1b82b6ff, 1).unwrap(), 4);
        assert_eq!(power_mode_value(4, 0, 0x1b82b6ff, 1).unwrap(), 0);
        assert!(power_mode_value(0, 2, 0x1b82b6ff, 1).is_err());
    }
    #[test]
    fn power_property_preserves_mirror_and_latency_bits() {
        let cap1 = (1 << 26) | (1 << 31);
        let cap2 = 3;
        assert_eq!(
            power_mode_value(1 | 2 | 8, 4, cap1, cap2).unwrap(),
            1 | 4 | 8
        );
        assert_eq!(power_mode_value(1 | 4 | 8, 0, cap1, cap2).unwrap(), 1 | 8);
    }
    #[test]
    fn unknown_mode_or_missing_power_feature_is_rejected() {
        assert!(power_mode_value(0, 8, 0, 3).is_err());
        assert!(power_mode_value(0, 0, 0, 0).is_err());
        assert!(power_mode_value(0x100, 4, 0, 1).is_err());
    }
}

pub fn phase_one_groups(rom: &Rom) -> Result<(u32, BTreeMap<u8, u64>)> {
    let units: Vec<_> = rom
        .identity
        .units
        .iter()
        .filter(|u| u.specifier == Some(0xe058))
        .collect();
    ensure!(
        units.len() == 1,
        "expected exactly one Phase One unit directory"
    );
    let unit = units[0];
    let model = unit.version.context("missing Phase One model code")?;
    let directory = rom
        .directories
        .iter()
        .find(|d| d.quadlet == unit.directory_quadlet)
        .context("unit directory missing")?;
    let nested: Vec<_> = directory.entries.iter().filter(|e| e.key == 0xfe).collect();
    ensure!(nested.len() <= 1, "ambiguous nested CSR directory");
    let mut bases = BTreeMap::new();
    for e in &directory.entries {
        if let Some(a) = e.csr_address {
            ensure!(bases.insert(e.key, a).is_none(), "duplicate unit CSR key");
        }
    }
    if let Some(n) = nested.first() {
        let child = rom
            .directories
            .iter()
            .find(|d| Some(d.quadlet) == n.target_quadlet)
            .context("missing nested CSR directory")?;
        let mut seen = std::collections::BTreeSet::new();
        for e in &child.entries {
            if let Some(a) = e.csr_address {
                ensure!(seen.insert(e.key), "duplicate nested CSR key");
                bases.insert(e.key, a);
            }
        }
    }
    for key in [0x78, 0x79, 0x7a] {
        ensure!(bases.contains_key(&key), "missing CSR group key {key:#x}");
    }
    Ok((model, bases))
}
