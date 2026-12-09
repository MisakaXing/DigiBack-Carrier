use crate::{features::FeatureSet, registry, rom::Rom, transport::Transport};
use anyhow::{ensure, Context, Result};
use serde::Serialize;
use serde_json::{json, Value};
use std::collections::BTreeMap;

#[derive(Debug, Clone, Serialize)]
pub struct Device {
    pub device: String,
    pub model: String,
    pub model_id: Option<u32>,
    pub serial: Option<String>,
    pub guid: String,
    pub recognized: bool,
    pub provider: String,
    pub identification_level: String,
    pub identity_source: String,
    pub leaf_identity: Option<crate::leaf_protocol::LeafIdentity>,
    pub family: String,
    pub features: Option<FeatureSet>,
    pub capture_protocol: Option<&'static str>,
    /// Experimental capture eligibility, not proof of real-body or render support.
    pub enhanced_ui_candidate: bool,
    pub enhanced_capture_reason: Option<String>,
    pub capability_error: Option<String>,
    pub feature_query_required: bool,
    pub back_info: Option<BackInfo>,
    #[serde(skip)]
    decimal_firmware_version: Option<bool>,
    pub supported: bool,
    pub support_reason: String,
    pub iso_values: Vec<u32>,
    pub factory_iso_values: Vec<u32>,
    pub generation: u32,
    pub capabilities: Option<Capabilities>,
    pub csr_bases: BTreeMap<String, u64>,
    pub rom: Rom,
}

#[derive(Debug, Clone, Serialize)]
pub struct BackInfo {
    pub firmware_version: Option<String>,
    pub boot_version: Option<String>,
    pub fpga_version: Option<String>,
    pub cpld_version: Option<String>,
    pub pavr_version: Option<String>,
    pub uifc_version: Option<String>,
    pub tgen_version: Option<String>,
    pub lifetime_captures: Option<u32>,
}

#[derive(Debug, Clone, Serialize)]
pub struct Capabilities {
    pub cap44: u32,
    pub cap48: u32,
    pub transfer: u32,
    pub raw_width: u32,
    pub raw_height: u32,
    pub pixel_format: u32,
    pub base_iso: u32,
    pub gain_word: u32,
    pub enhanced_mode: bool,
    pub emcsr_compatibility_mapping: bool,
}

fn checked_read<T: Transport>(transport: &mut T, generation: u32, address: u64) -> Result<u32> {
    ensure!(transport.checked_generation()?==generation, "bus reset before feature read");
    let value=transport.read(address)?;
    ensure!(transport.checked_generation()?==generation, "bus reset during feature read");
    Ok(value)
}

// Capture One 9 0x1022e9d0 formats the same packed word for Main and FPGA.
fn format_firmware_version(word: u32, decimal: bool) -> Option<String> {
    if matches!(word & 0x7fff_ffff, 0 | 0x7fff_ffff) {
        return None;
    }
    let [major, minor, qualifier, build] = word.to_be_bytes();
    let major = major & 0x7f;
    if decimal {
        let mut version = format!("{major}.{minor:02}");
        let patch = u16::from_be_bytes([qualifier, build]);
        if patch != 0 {
            version.push_str(&format!(".{patch}"));
        }
        return Some(version);
    }

    let mut version = format!("{major:x}.{:x}", minor >> 4);
    if minor & 0xf != 0 {
        version.push_str(&format!(".{:x}", minor & 0xf));
    }
    let suffix = match qualifier {
        0x20 => 'd',
        0x40 => 'a',
        0x60 => 'b',
        0x80 => return Some(version),
        0x00 => return Some(version), // The native wide-string append stops at its leading NUL.
        _ => '?',
    };
    version.push(suffix);
    version.push_str(&build.to_string());
    Some(version)
}

impl Device {
    pub fn identify(path: &str, rom: Rom, generation: u32) -> Result<Self> {
        let units: Vec<_> = rom
            .units
            .iter()
            .filter(|u| u.specifier_id == Some(0xe058))
            .collect();
        let unit = (units.len() == 1).then(|| units[0]);
        let model_id = unit.and_then(|u| u.model_id);
        let found = model_id.and_then(registry::lookup);
        let mut device = Self { device:path.into(), model: found.map(|m|m.name.clone()).unwrap_or_else(||"Unknown Phase One / IEEE1394 device".into()), model_id, serial:rom.serial.clone(), guid:rom.guid.clone(), recognized: found.is_some(), provider:found.map(|m|m.provider.clone()).unwrap_or_default(), identification_level:if found.is_some(){"model"}else{"unknown"}.into(), identity_source:"configuration-rom".into(), leaf_identity:None, family:found.map(|m|m.family.clone()).unwrap_or_default(), features:None, capture_protocol:None, enhanced_ui_candidate:false, enhanced_capture_reason:None, capability_error:None, feature_query_required:false, back_info:None, decimal_firmware_version:None, supported:false, support_reason: "Read-only until live capability and geometry checks pass; supported capture profile: LightPhase BB01 only".into(), iso_values:Vec::new(), factory_iso_values:found.map(|m|m.iso.clone()).unwrap_or_default(), generation, capabilities: None, csr_bases:unit.map(|u|u.csr_bases.clone()).unwrap_or_default(), rom };
        device.identify_leaf_rom();
        Ok(device)
    }
    pub fn discover<T: Transport>(transport: &mut T, path: &str) -> Result<Self> {
        let generation = transport.checked_generation()?;
        let rom = Rom::from_words(transport.rom()?)?;
        ensure!(
            transport.checked_generation()? == generation,
            "bus reset during ROM discovery"
        );
        let mut device = Self::identify(path, rom, generation)?;
        // Model identity survives optional capability-query failures. Unknown
        // units are never probed at guessed CSR addresses.
        device.identify_leaf_sysfs();
        if device.provider == "phase-one-csr" && device.recognized && device.csr_bases.contains_key("CSCSR") {
            if let Err(error) = device.read_features(transport, false) {
                device.capability_error = Some(format!("{error:#}"));
            }
        }
        ensure!(
            transport.checked_generation()? == generation,
            "bus reset during capability discovery"
        );
        Ok(device)
    }
    /// Identity-only recovery must remain usable when optional CS44/geometry
    /// discovery fails. ROM CRC, exact GUID, known model and generation remain
    /// mandatory; this path never grants general capture or ISO support.
    pub fn discover_identity<T: Transport>(transport: &mut T, path: &str) -> Result<Self> {
        let generation = transport.checked_generation()?;
        let rom = Rom::from_words(transport.rom()?)?;
        ensure!(transport.checked_generation()? == generation, "bus reset during identity discovery");
        Self::identify(path, rom, generation)
    }

    /// Optional About data. Use the camera's own ROM mapping and keep this off
    /// the capture/ISO/recovery paths. An unavailable register leaves its field empty.
    pub fn read_back_info<T: Transport>(&mut self, transport: &mut T) {
        self.back_info = None;
        if self.provider != "phase-one-csr" || !self.recognized {
            return;
        }

        let mut read = |base, offset| {
            let address = self.base(base).ok()? + offset;
            checked_read(transport, self.generation, address).ok()
        };
        // Capture One 9 uses explicit ROM groups in preference to FCSR windows.
        let lifetime_captures = read("CSCSR", 0x60).filter(|&value| value != u32::MAX);
        let mut version = |base, offset| {
            let decimal = self.decimal_firmware_version?;
            format_firmware_version(read(base, offset)?, decimal)
        };
        let firmware_version = version("CSCSR", 0x40);
        let boot_version = version("CSCSR", 0x3c);
        let fpga_version = version("FCSR", 0);
        let cpld_version = if self.csr_bases.contains_key("CPLD1") {
            version("CPLD1", 0)
        } else {
            version("FCSR", 0x1000)
        };
        let pavr_version = if self.csr_bases.contains_key("PAVR") {
            version("PAVR", 0)
        } else {
            version("FCSR", 0x2000)
        };
        let uifc_version = if self.csr_bases.contains_key("UAVR") {
            version("UAVR", 0)
        } else {
            version("FCSR", 0x3000)
        };
        let tgen_version = self.capabilities.as_ref()
            .filter(|cap| cap.cap48 & (1 << 9) != 0)
            .and_then(|_| version("CSCSR", 0x84));

        if transport.checked_generation().ok() == Some(self.generation) {
            self.back_info = Some(BackInfo { firmware_version, boot_version, fpga_version,
                cpld_version, pavr_version, uifc_version, tgen_version, lifetime_captures });
        }
    }
    fn identify_leaf_rom(&mut self) {
        if self.provider == "phase-one-csr" { return; }
        // In SBP2, key13 is the unit software version, not a Phase One model ID.
        if !self.rom.units.iter().any(|u|u.specifier_id==Some(0x609e)&&u.model_id==Some(0x10483)) { return; }
        if let Some(model)=self.rom.identity_texts.iter().find_map(|text|registry::lookup_leaf_model_name(text)) {
            self.apply_leaf_model(model,"configuration-rom-model-text");
        } else {
            let text=self.rom.identity_texts.join(" ").to_ascii_uppercase();
            if text.contains("CREO") && (text.contains("LEAF DIGITAL BACK")||text.contains("LEAF_DIGITAL_BACK")) {
                self.apply_leaf_provider("configuration-rom-provider-text");
            }
        }
    }
    fn apply_leaf_provider(&mut self, source:&str) {
        self.provider="leaf-sbp2".into();self.family="leaf".into();
        self.model="Leaf FireWire (exact model pending device query)".into();
        self.model_id=None;self.recognized=false;self.identification_level="provider".into();
        self.identity_source=source.into();self.csr_bases.clear();
        self.support_reason="Leaf SBP2 protocol; exact model and ISO require Leaf device descriptors, never Phase One CSR writes".into();
    }
    fn apply_leaf_model(&mut self, model:&registry::LeafModel, source:&str) {
        self.apply_leaf_provider(source);self.model=model.name.clone();self.family=model.family.clone();
        self.recognized=true;self.identification_level="model".into();
        self.factory_iso_values=model.iso.clone().unwrap_or_default();
    }
    pub fn apply_leaf_identity(&mut self, identity:crate::leaf_protocol::LeafIdentity) {
        if self.provider!="leaf-sbp2" {return;}
        if let Some(model)=identity.sdk_model_type.and_then(registry::lookup_leaf_model_type) {
            self.apply_leaf_model(model,"leaf-sdk-read-property");
        }
        if let Some(serial)=identity.camera_body_serial.as_ref() {self.serial=Some(serial.clone());}
        self.leaf_identity=Some(identity);
    }
    #[cfg(target_os="linux")]
    fn identify_leaf_sysfs(&mut self) {
        if self.provider=="phase-one-csr" || !self.rom.units.iter().any(|u|u.specifier_id==Some(0x609e)&&u.model_id==Some(0x10483)) {return;}
        let Some(node)=std::path::Path::new(&self.device).file_name() else{return};
        let Ok(root)=std::fs::canonicalize(std::path::Path::new("/sys/bus/firewire/devices").join(node)) else{return};
        let Ok(entries)=std::fs::read_dir("/sys/class/scsi_generic") else{return};
        for entry in entries.flatten() {
            let Ok(device)=std::fs::canonicalize(entry.path().join("device")) else{continue};
            if !device.starts_with(&root) {continue;}
            let vendor=std::fs::read_to_string(device.join("vendor")).unwrap_or_default();
            let product=std::fs::read_to_string(device.join("model")).unwrap_or_default();
            let vendor=vendor.trim();let product=product.trim();
            if vendor.eq_ignore_ascii_case("CREO") && product.eq_ignore_ascii_case("LEAF DIGITAL BACK") {
                self.apply_leaf_provider("linux-sbp2-scsi-inquiry");
                // Exact camera vendor/product, correct SBP2 unit and sysfs
                // ancestry are all established before the whitelisted query.
                let sg_name=entry.file_name();let name=sg_name.to_string_lossy();
                if name.strip_prefix("sg").is_some_and(|n|!n.is_empty()&&n.bytes().all(|b|b.is_ascii_digit())) {
                    match crate::leaf_scsi::read_identity(&std::path::Path::new("/dev").join(&sg_name)) {
                        Ok(identity)=>self.apply_leaf_identity(identity),
                        Err(error)=>self.capability_error=Some(format!("Leaf identity query: {error:#}")),
                    }
                }
            }
            if matches!(vendor.to_ascii_uppercase().as_str(),"CREO"|"LEAF"|"MAMIYA") {
                if let Some(model)=registry::lookup_leaf_model_name(product) {
                    self.apply_leaf_model(model,"linux-sbp2-scsi-inquiry-model");
                }
            }
        }
    }
    #[cfg(not(target_os="linux"))]
    fn identify_leaf_sysfs(&mut self) {}

    /// Explicit user operation: initialize the native mode-0 query context.
    /// IS2b4 has only a recovered setter; normal discovery never reads/writes it.
    pub fn discover_with_feature_query<T: Transport>(transport: &mut T, path: &str) -> Result<Self> {
        let mut device = Self::discover(transport, path)?;
        if device.provider=="leaf-sbp2" {return Ok(device);}
        ensure!(device.recognized, "unrecognized camera; feature queries refused");
        device.read_features(transport, true)?;
        device.capability_error = None;
        Ok(device)
    }

    fn read_features<T: Transport>(&mut self, transport: &mut T, initialize_query: bool) -> Result<()> {
        self.enhanced_ui_candidate = false;
        self.enhanced_capture_reason = None;
        let generation = self.generation;
        let cs = self.base("CSCSR")?;
        let cap44 = checked_read(transport, generation, cs + 0x44)?;
        let cap48 = checked_read(transport, generation, cs + 0x48)?;
        self.capture_protocol = Some(if cap48 & (1 << 8) != 0 {"enhanced"} else {"legacy"});
        // Capture One 9 0x1022f260 always uses the decimal format for these
        // model IDs and otherwise chooses it with CSCSR48 bit 19.
        self.decimal_firmware_version = Some(matches!(self.model_id, Some(0x70..=0x72))
            || cap48 & (1 << 19) != 0);
        let compatibility = !self.csr_bases.contains_key("EMCSR") && cap48 & (1 << 7) != 0;
        if compatibility {
            if let Some(ts) = self.csr_bases.get("TSCSR").copied() {
                self.csr_bases.insert("EMCSR".into(), ts + 0x100);
            }
        }
        let is = self.base("ISCSR")?;
        let needs_query = cap48 & (1 << 12) != 0;
        if initialize_query && needs_query {
            ensure!(checked_read(transport, generation, self.base("TSCSR")? + 8)? == 0,
                "stop capture before initializing the sensor-mode query context");
            // Native FUN_1022c320 -> FUN_1022ffd0 passes query mode 0.
            // Only a setter has been established for IS2b4: do not invent a
            // readback or restore an unknown prior value of this query selector.
            ensure!(transport.checked_generation()?==generation, "bus reset before feature query");
            transport.write(is + 0x2b4, 0)?;
            ensure!(transport.checked_generation()?==generation, "bus reset during feature query");
        }
        let (base_iso, bitmap) = if needs_query && !initialize_query { (None, None) }
        else {
            let base = checked_read(transport, generation, cs + 0x30)? & 0xffff;
            let bitmap = if cap44 & (1 << 14) != 0 {
                Some(checked_read(transport, generation, cs + 0x78)?)
            } else { None };
            (Some(base), bitmap)
        };
        self.feature_query_required = needs_query && !initialize_query;
        let mut features = FeatureSet::from_model_and_caps(self.model_id.context("missing model ID")?,
            &self.factory_iso_values, cap44, cap48, base_iso, bitmap);
        if self.feature_query_required {
            features.iso.ready = false;
            features.iso.usable_values.clear();
            features.iso.reason = "Read model features explicitly: native mode-0 query context is required".into();
        }
        // A gain option also needs the actual selector to be a known 0/1 word.
        if cap44 & (1 << 14) == 0 && cap44 & (1 << 17) != 0 {
            let gain = checked_read(transport, generation, is + 0x12c)?;
            if gain & 0xffff > 1 {
                features.iso.ready=false;features.iso.usable_values.clear();
                features.iso.reason="Unknown hardware gain selector; ISO writes disabled".into();
            }
        }
        self.iso_values = features.iso.usable_values.clone();
        self.features = Some(features);
        self.support_reason = if self.capture_protocol == Some("enhanced") {
            "Enhanced optical-back capture selected from live capabilities; physical validation pending".into()
        } else {
            "Model identified; board display capture is validated only for the implemented LightPhase/H25 profiles".into()
        };
        if self.capture_protocol == Some("legacy") && matches!(self.model_id,Some(0x42|0x50)) {
            let c = Capabilities {
                cap44, cap48,
                transfer: checked_read(transport, generation, cs + 0x6c)?,
                raw_width: checked_read(transport, generation, cs + 4)? & 0xffff,
                raw_height: checked_read(transport, generation, cs + 8)? & 0xffff,
                pixel_format: checked_read(transport, generation, cs + 0x38)?,
                base_iso: base_iso.unwrap_or(0),
                gain_word: checked_read(transport, generation, is + 0x12c)?,
                enhanced_mode: cap48 & (1 << 8) != 0,
                emcsr_compatibility_mapping: compatibility,
            };
            self.supported = cap44 == 0x00163bbf && cap48 == 0
                && c.raw_width == 3120 && c.raw_height == 2060 && c.pixel_format == 0x4000
                && c.base_iso == 50 && c.gain_word & 0xffff <= 1
                && c.transfer & 0xff_ffff >= 2048 && self.csr_bases.contains_key("TSCSR");
            if self.model_id==Some(0x50) {
                self.supported = cap44 & (1<<23) != 0 && cap48 & (1<<8) == 0
                    && c.raw_width==4134 && c.raw_height==5488 && c.pixel_format==0x4000
                    && c.base_iso==50 && c.gain_word&0xffff<=1 && c.transfer&0xffffff>=4096
                    && c.transfer>>24>=2 && self.csr_bases.contains_key("TSCSR");
            }
            if self.supported {
                self.support_reason=format!("Legacy {} capture profile: live geometry, packet protocol and ISO verified before arming",self.model);
            }
            self.capabilities = Some(c);
        }
        if self.capture_protocol == Some("enhanced") {
            let check = checked_read(transport, generation, cs + 0x38).and_then(|format| {
                crate::enhanced_capture::check_ui_candidate(self, cap44, cap48, format)
            });
            match check {
                Ok(()) => self.enhanced_ui_candidate = true,
                Err(e) => self.enhanced_capture_reason = Some(format!("{e:#}")),
            }
        }
        Ok(())
    }

    pub fn capture_packet_bytes(&self)->Result<usize> {
        self.require_supported()?;
        Ok(if self.model_id==Some(0x50){4096}else{2048})
    }
    pub fn capture_header_bytes(&self)->Result<usize> {
        let c=self.capabilities.as_ref().context("missing capture capabilities")?;
        Ok(if c.cap44&(1<<23)!=0{4}else{0})
    }
    pub fn capture_sensor_bytes(&self)->Result<usize> {
        let c=self.capabilities.as_ref().context("missing capture capabilities")?;
        Ok(c.raw_width as usize*c.raw_height as usize*2)
    }
    pub fn capture_packet_count(&self)->Result<usize> {
        Ok(self.capture_sensor_bytes()?.div_ceil(self.capture_packet_bytes()?-self.capture_header_bytes()?))
    }
    pub fn capture_software_gain(&self,iso:u32)->Result<u32> {
        self.features.as_ref().context("missing ISO features")?.iso.options.iter()
            .find(|option|option.iso==iso&&option.usable).map(|option|option.software_factor)
            .context("ISO has no capture processing plan")
    }
    pub fn base(&self, name: &str) -> Result<u64> {
        self.csr_bases
            .get(name)
            .copied()
            .with_context(|| format!("missing {name}"))
    }
    pub fn require_supported(&self) -> Result<()> {
        ensure!(self.supported, "{}", self.support_reason);
        Ok(())
    }
}

/// Explicit recovery on the dedicated back after a host crash. Native holds
/// the exclusive cdev lock. This stops transport only; it is not CCD sleep.
/// Original CaptureCore FUN_102305a0 waits 100 ms after disabling TSCSR+8.
pub const TRANSFER_DISABLE_SETTLE: std::time::Duration = std::time::Duration::from_millis(100);

/// The historical cold recovery works even if capability discovery is incomplete.
/// Check the identity and try *only* the read-only protocol bit. Never send
/// the legacy transfer-stop sequence to a positively identified Enhanced back.
pub fn check_recovery_protocol<T: Transport>(io: &mut T, d: &Device, guid: &str) -> Result<()> {
    ensure!(d.recognized && d.provider=="phase-one-csr" && matches!(d.model_id, Some(0x42 | 0x50)),
        "not a known Legacy recovery identity");
    ensure!(guid.len()==16 && guid.bytes().all(|b| b.is_ascii_hexdigit()) && d.guid.eq_ignore_ascii_case(guid),
        "recovery GUID mismatch");
    ensure!(io.checked_generation()?==d.generation, "bus reset before recovery protocol check");
    let address = d.base("CSCSR")?.checked_add(0x48).context("invalid capability CSR")?;
    let capabilities = io.read(address);
    ensure!(io.checked_generation()?==d.generation, "bus reset during recovery protocol check");
    if let Ok(cap48) = capabilities {
        ensure!(cap48 & (1<<8)==0, "refusing legacy recovery on Enhanced protocol");
    }
    Ok(())
}

pub fn recover_transfer<T: Transport>(transport: &mut T, device: &Device, expected_guid: &str) -> Result<Value> {
    ensure!(device.capture_protocol != Some("enhanced"), "refusing legacy recovery on Enhanced protocol");
    ensure!(device.recognized && device.provider == "phase-one-csr" && matches!(device.model_id, Some(0x42 | 0x50)),
            "transfer recovery requires a known LightPhase/H25 ROM identity");
    ensure!(expected_guid.len() == 16 && expected_guid.bytes().all(|b| b.is_ascii_hexdigit()), "expected GUID must be exactly 16 hex digits");
    ensure!(device.guid == expected_guid.to_ascii_lowercase(), "recovery GUID mismatch");
    ensure!(transport.checked_generation()? == device.generation, "bus reset before recovery");
    let address = device.base("TSCSR")? + 8;
    let previous = transport.read(address)?;
    ensure!(transport.checked_generation()? == device.generation, "bus reset during recovery read");
    ensure!(previous == 0 || previous == 1, "unknown transfer state; recovery refused");
    if previous == 1 {
        transport.write(address, 0)?;
        std::thread::sleep(TRANSFER_DISABLE_SETTLE);
    }
    ensure!(transport.checked_generation()? == device.generation, "bus reset during recovery write");
    let after = transport.read(address)?;
    ensure!(transport.checked_generation()? == device.generation, "bus reset during recovery readback");
    ensure!(after == 0, "transfer stop readback mismatch");
    Ok(json!({"event":"complete","operation":"recover-transfer","guid":device.guid,"previous_ts_enable":previous,"ts_enable":after,"recovered":previous == 1,"ccd_sleep_sent":false,"identity_only":true}))
}

pub fn set_iso<T: Transport>(transport: &mut T, device: &Device, iso: u32) -> Result<u32> {
    ensure!(device.recognized, "unrecognized camera; ISO writes refused");
    ensure!(transport.checked_generation()? == device.generation, "bus reset; rediscover device before writing");
    ensure!(checked_read(transport, device.generation, device.base("TSCSR")? + 8)? == 0,
        "camera transfer is active; stop capture before changing ISO");
    let fresh = Device::discover_with_feature_query(transport, &device.device)?;
    ensure!(fresh.guid == device.guid && fresh.model_id == device.model_id && fresh.generation == device.generation,
        "camera identity changed before ISO write");
    let features = fresh.features.as_ref().context("camera features unavailable")?;
    ensure!(features.iso.ready && fresh.iso_values.contains(&iso), "ISO {iso} is unavailable for {}: {}", fresh.model, features.iso.reason);
    let option = features.iso.options.iter().find(|o|o.iso==iso && o.usable).context("ISO has no hardware control")?;
    let address = device.base("ISCSR")? + option.register_offset.context("missing ISO register")?;
    let previous = checked_read(transport, device.generation, address)?;
    let value = option.register_value(previous)?;
    let result = (|| -> Result<()> {
        transport.write(address, value)?;
        ensure!(
            transport.read(address)? == value,
            "ISO gain readback mismatch"
        );
        ensure!(
            transport.checked_generation()? == device.generation,
            "bus reset while setting ISO"
        );
        Ok(())
    })();
    if let Err(error) = result {
        let restore = if transport.checked_generation()? == device.generation {
            transport.write(address, previous).and_then(|_| {
                ensure!(
                    transport.read(address)? == previous,
                    "original ISO restore readback mismatch"
                );
                Ok(())
            })
        } else {
            Err(anyhow::anyhow!(
                "bus reset: restore skipped to avoid stale node write"
            ))
        };
        return Err(error.context(format!(
            "ISO write failed; original gain restoration: {}",
            match restore {
                Ok(()) => "verified".into(),
                Err(e) => format!("{e:#}"),
            }
        )));
    }
    Ok(value)
}

/// Read only documented Legacy BB01 fields, preserving the original words.
/// Integration factor * ticks is microseconds; orientation/input bits stay raw.
pub fn status<T: Transport>(transport: &mut T, device: &Device) -> Result<Value> {
    device.require_supported()?;
    ensure!(
        transport.checked_generation()? == device.generation,
        "bus reset before status"
    );
    let cs = device.base("CSCSR")?;
    let is = device.base("ISCSR")?;
    let ts = device.base("TSCSR")?;
    let mut registers = BTreeMap::new();
    for (name, address) in [
        ("ts_packet", ts),
        ("ts_channel_speed", ts + 4),
        ("ts_enable", ts + 8),
        ("input_signals", is + 8),
        ("integration_ticks", is + 0x0c),
        ("orientation_word", is + 0x30),
        ("gain_word", is + 0x12c),
        ("scrambling_seed", is + 0x200),
        ("integration_factor", cs + 0x20),
        ("image_counter", cs + 0x60),
    ] {
        registers.insert(name, transport.read(address)?);
    }
    ensure!(
        transport.checked_generation()? == device.generation,
        "bus reset during status"
    );
    let factor = registers["integration_factor"] & 0xffff;
    let ticks = registers["integration_ticks"] & 0xffff;
    let exposure_us = (factor != 0).then(|| u64::from(factor) * u64::from(ticks));
    Ok(json!({"guid":device.guid,"generation":device.generation,
        "registers":registers,"integration_factor":factor,"integration_ticks":ticks,
        "exposure_microseconds":exposure_us,
        "exposure_seconds":exposure_us.map(|v|v as f64/1_000_000.0),
        "note":"Input/orientation words are uninterpreted; an exposure time does not alone confirm a valid scene."}))
}

#[cfg(test)]
mod enhanced_discovery_tests {
    use super::*;
    use crate::transport::Packet;
    // Real legacy model identity, synthetic Enhanced capability words. The
    // probe must use the live route, without any Legacy-only geometry reads.
    struct Probe { words:Vec<u32>, cs:u64, cap44:u32 }
    impl Transport for Probe {
        fn generation(&self)->u32{7}
        fn rom(&mut self)->Result<Vec<u32>>{Ok(self.words.clone())}
        fn read(&mut self,addr:u64)->Result<u32>{
            match addr.checked_sub(self.cs) {
                Some(0x44) => Ok(self.cap44), Some(0x48) => Ok((1<<8)|(1<<7)),
                Some(0x38) => Ok(0x4000), Some(0x30) => Ok(50),
                _ => anyhow::bail!("unexpected non-capability discovery read"),
            }
        }
        fn write(&mut self,_:u64,_:u32)->Result<()>{panic!("discovery must never write")}
        fn rx_start(&mut self,_:u32,_:u32,_:u32)->Result<u32>{unreachable!()}
        fn rx_next(&mut self,_:usize,_:u32)->Result<Option<Packet>>{unreachable!()}
        fn rx_stop(&mut self)->Result<()>{unreachable!()}
    }
    #[test]
    fn automatic_route_is_not_determined_by_model_or_iso_ui() {
        let rom=Rom::from_wire(include!("../fixtures/h25-cc001193-rom.rs")).unwrap();
        let d=Device::identify("offline",rom,7).unwrap();
        let mut io=Probe{words:d.rom.words.clone(),cs:d.base("CSCSR").unwrap(),cap44:1<<23};
        for ready in [true,false] {
            if !ready {io.cap44=0;}
            let probed=Device::discover(&mut io,"offline").unwrap();
            assert_eq!(probed.model_id,Some(0x50));
            assert_eq!(probed.capture_protocol,Some("enhanced"));
            assert!(!probed.supported);
            assert_eq!(probed.enhanced_ui_candidate,ready,"{:?}",probed.enhanced_capture_reason);
            assert_eq!(probed.enhanced_capture_reason.is_none(),ready);
            assert!(probed.capability_error.is_none());
        }
    }
}
