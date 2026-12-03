//! Pure, evidence-bound FireWire capability policy. No device I/O occurs here.
//! Capture One 9 P1CaptureCoreNet32.dll SHA256 40d2d17a...47b75c99.
use anyhow::{ensure, Result};
use serde::{Deserialize, Serialize};
use std::sync::OnceLock;

#[derive(Debug, Clone, Serialize)]
pub struct Availability {
    pub hardware_supported: bool,
    pub implemented: bool,
    pub ready: bool,
    pub reason: String,
}
impl Availability {
    fn gate(hardware_supported: bool, implemented: bool, reason: &str) -> Self {
        Self {
            hardware_supported,
            implemented,
            ready: hardware_supported && implemented,
            reason: reason.into(),
        }
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct IsoOption {
    pub iso: u32,
    pub gain_selector: Option<u16>,
    pub software_factor: u32,
    pub register_offset: Option<u64>,
    pub register_low16: Option<u16>,
    pub usable: bool,
    pub reason: String,
}
impl IsoOption {
    /// Preserve unrelated bits in either original low-16 ISO/gain field.
    pub fn register_value(&self, previous_word: u32) -> Result<u32> {
        ensure!(
            self.usable,
            "ISO {} is unavailable: {}",
            self.iso,
            self.reason
        );
        let low = self
            .register_low16
            .ok_or_else(|| anyhow::anyhow!("ISO has no hardware write"))?;
        if self.register_offset == Some(0x12c) {
            ensure!(
                previous_word & 0xffff <= 1,
                "unknown hardware gain selector"
            );
            ensure!(low <= 1, "invalid hardware gain selector");
        }
        Ok((previous_word & 0xffff0000) | u32::from(low))
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct IsoFeature {
    pub hardware_supported: bool,
    pub implemented: bool,
    pub ready: bool,
    pub reason: String,
    pub source: String,
    pub advertised_values: Vec<u32>,
    pub usable_values: Vec<u32>,
    pub options: Vec<IsoOption>,
}

#[derive(Debug, Clone, Serialize)]
pub struct FeatureSet {
    pub protocol: String,
    pub iso: IsoFeature,
    pub hardware_gain: Availability,
    pub host_capture: Availability,
    pub transfer_status: Availability,
    pub retransmission: Availability,
    pub hardware_white_balance: Availability,
    pub sensor_mode: Availability,
    pub power_mode: Availability,
    pub power_mode_values: Vec<u32>,
    pub zero_latency: Availability,
    pub safe_mirror_up: Availability,
}

#[derive(Debug, Clone, Deserialize)]
struct IsoMask {
    mask: u32,
    iso: u32,
}
#[derive(Deserialize)]
struct IsoTable {
    rows: Vec<IsoMask>,
}

/// Original FUN_1022ffd0 and 54x8-byte table at VA 0x103c8d98.
/// Bit31 chooses an alternate bank; it is not an independent ISO bit.
pub fn direct_iso_values(model_id: u32, raw_bitmap: u32) -> Vec<u32> {
    static TABLE: OnceLock<IsoTable> = OnceLock::new();
    let table = TABLE.get_or_init(|| {
        serde_json::from_str(include_str!(
            "../profiles/firewire-direct-iso-captureone9.json"
        ))
        .expect("embedded direct ISO table")
    });
    let bitmap = if matches!(model_id & 0xfffff, 0x46 | 0x47) {
        raw_bitmap | 0x48000
    } else {
        raw_bitmap
    };
    table
        .rows
        .iter()
        .filter(|entry| bitmap & (entry.mask | 0x80000000) == entry.mask)
        .map(|entry| entry.iso)
        .collect()
}

impl FeatureSet {
    /// Caller must first establish a recognized camera and actual CSR mapping.
    /// Static model records alone cannot advertise any writable controls.
    pub fn from_model_and_caps(
        model_id: u32,
        factory_iso: &[u32],
        cap44: u32,
        cap48: u32,
        base_iso: Option<u32>,
        direct_iso_bitmap: Option<u32>,
    ) -> Self {
        let direct = cap44 & (1 << 14) != 0;
        let gain = cap44 & (1 << 17) != 0;
        let enhanced = cap48 & (1 << 8) != 0;
        let advertised: Vec<u32> = if direct {
            direct_iso_bitmap
                .map(|bits| direct_iso_values(model_id, bits))
                .unwrap_or_default()
        } else {
            factory_iso.to_vec()
        };
        let mut options = Vec::new();
        for &iso in &advertised {
            if direct {
                let valid = iso > 0 && iso <= u16::MAX as u32;
                options.push(IsoOption {
                    iso,
                    gain_selector: None,
                    software_factor: 1,
                    register_offset: Some(0x14c),
                    register_low16: u16::try_from(iso).ok(),
                    usable: valid,
                    reason: if valid {
                        "direct ISO field, gated by CS44 bit14"
                    } else {
                        "ISO does not fit native low16 field"
                    }
                    .into(),
                });
            } else {
                let base = base_iso.filter(|b| *b > 0);
                let selector = base.map(|b| u16::from(iso > b && gain));
                let software_factor = base
                    .map(|b| ((iso / b) / (if selector == Some(1) { 2 } else { 1 })).max(1))
                    .unwrap_or(1);
                // More static ISO values may require a host software multiplier.
                // Do not pretend that writing gain1 alone implements ISO400 etc.
                let exact_hardware =
                    base.is_some_and(|b| iso == b || (gain && b.checked_mul(2) == Some(iso)));
                let h25_software = model_id==0x50 && base==Some(50) && gain && matches!(iso,50|100|200|400);
                let usable = gain && (exact_hardware && software_factor == 1 || h25_software);
                let reason = if base.is_none() {
                    "base ISO has not been verified"
                } else if !gain {
                    "no hardware gain capability; host ISO scaling is unimplemented"
                } else if h25_software && software_factor>1 {
                    "H25 hardware gain plus explicit software scaling in captured RAW metadata and GPU development"
                } else if !usable {
                    "requires host software ISO scaling; unimplemented"
                } else {
                    "factory ISO and native hardware gain selector; no software scaling"
                };
                options.push(IsoOption {
                    iso,
                    gain_selector: selector,
                    software_factor,
                    register_offset: gain.then_some(0x12c),
                    register_low16: if gain { selector } else { None },
                    usable,
                    reason: reason.into(),
                });
            }
        }
        let usable_values: Vec<_> = options.iter().filter(|o| o.usable).map(|o| o.iso).collect();
        let iso_reason = if direct && direct_iso_bitmap.is_none() {
            "direct ISO capability present; live CS78 bitmap is still required"
        } else if usable_values.is_empty() {
            "no verified hardware ISO option is currently usable"
        } else {
            "hardware ISO control available; capture support is evaluated separately"
        };
        let mode_mask = u32::from(cap44 & (1 << 26) != 0)
            | if cap44 & (1 << 31) != 0 { 2 } else { 0 }
            | if cap48 & 1 != 0 { 4 } else { 0 }
            | if cap48 & 2 != 0 { 8 } else { 0 };
        let mut power_values = Vec::new();
        if mode_mask & 6 != 0 {
            power_values.push(0);
            if mode_mask & 2 != 0 {
                power_values.push(2)
            }
            if mode_mask & 4 != 0 {
                power_values.push(4)
            }
        }
        Self {
            protocol: if enhanced { "enhanced" } else { "legacy" }.into(),
            iso: IsoFeature {
                hardware_supported: direct || gain,
                implemented: true,
                ready: !usable_values.is_empty(),
                reason: iso_reason.into(),
                source: if direct {
                    "live-cscsr-78-bitmap"
                } else {
                    "captureone-model-table"
                }
                .into(),
                advertised_values: advertised,
                usable_values,
                options,
            },
            hardware_gain: Availability::gate(gain, true, "CS44 bit17; IS12c low16 selector0/1"),
            host_capture: Availability::gate(
                cap44 & (1 << 28) != 0,
                false,
                "CS44 bit28; host-trigger command path has not been implemented",
            ),
            transfer_status: Availability::gate(
                cap44 & (1 << 23) != 0,
                model_id == 0x50 && !enhanced,
                if model_id == 0x50 && !enhanced {
                    "Legacy H25 TS18 completion polling is implemented; requires CS44 bit23"
                } else {
                    "CS44 bit23; TS18 completion polling is unimplemented for this capture route"
                },
            ),
            retransmission: Availability::gate(
                cap44 & (1 << 25) != 0,
                false,
                "CS44 bit25; retransmission protocol unimplemented",
            ),
            hardware_white_balance: Availability::gate(
                cap48 & (1 << 4) != 0 || cap48 & ((1 << 8) | (1 << 5)) == ((1 << 8) | (1 << 5)),
                false,
                "CS48 bit4 OR (bit8 AND bit5); hardware WB write unimplemented",
            ),
            sensor_mode: Availability::gate(
                cap48 & (1 << 12) != 0,
                false,
                "CS48 bit12; ISO/geometry query context uses IS2b4",
            ),
            power_mode: Availability::gate(
                mode_mask & 6 != 0,
                false,
                "CS44 bit31/CS48 bit0; power-mode setter unimplemented",
            ),
            power_mode_values: power_values,
            zero_latency: Availability::gate(
                mode_mask & 8 != 0,
                false,
                "CS48 bit1; shutter latency setter unimplemented",
            ),
            safe_mirror_up: Availability::gate(
                mode_mask & 1 != 0,
                false,
                "CS44 bit26; mirror-up mode setter unimplemented",
            ),
        }
    }
}
