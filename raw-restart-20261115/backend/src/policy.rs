//! Pure acquisition/ISO routing from live capability words, separate from cdev I/O.
use crate::catalog;
use anyhow::{ensure, Context, Result};
use serde::Serialize;

#[derive(Debug, Clone, Serialize)]
pub struct CapturePolicy {
    pub agent: &'static str,
    pub private_header_bytes: u32,
    pub begin_transfer_command: Option<u8>,
    pub completion_status_poll: bool,
    pub retransmission_advertised: bool,
    pub retransmission_implemented: bool,
    pub sensor_selector_supported: bool,
    pub storage_handshake_supported: bool,
    pub legacy_hardware_wb_supported: bool,
    pub capture_blockers: Vec<&'static str>,
    pub hardware_capture_evidence: &'static str,
}
impl CapturePolicy {
    pub fn from_live(model: u32, primary: u32, secondary: u32) -> Self {
        let mut blockers = Vec::new();
        if catalog::lookup(model).is_none() { blockers.push("model absent from versioned Phase One catalog"); }
        if secondary & (1 << 8) != 0 { blockers.push("Enhanced capture lifecycle/framing binding is incomplete; protocol primitives exist but cannot substitute Legacy"); }
        let tagged = primary & (1 << 23) != 0;
        Self {
            agent: if secondary & (1 << 8) != 0 { "enhanced" } else { "legacy" },
            private_header_bytes: if tagged {4} else {0},
            begin_transfer_command: tagged.then_some(0x81),
            completion_status_poll: tagged,
            retransmission_advertised: primary & (1 << 25) != 0,
            retransmission_implemented: false,
            sensor_selector_supported: secondary & (1<<12)!=0,
            storage_handshake_supported: secondary & (1<<2)!=0,
            legacy_hardware_wb_supported: secondary & (1<<8)==0 && secondary & (1<<4)!=0,
            capture_blockers: blockers,
            hardware_capture_evidence: if matches!(model,0x42|0x50) { "scene RAW received on tested individual backs; not every device/firmware validated" } else { "no physical acquisition validation for this model" },
        }
    }
    pub fn require_capture(&self) -> Result<()> {
        ensure!(self.capture_blockers.is_empty(), "{}", self.capture_blockers.join("; "));
        Ok(())
    }
}

#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct IsoPlan {
    pub requested_iso: u32,
    pub base_iso: u32,
    pub direct_iso: bool,
    pub gain_selector: Option<u32>,
    /// Must be applied once by development/IIQ metadata; never multiply stored sensor samples.
    /// Direct-ISO devices require the original post-exposure base/gain query;
    /// this pre-capture plan leaves None until the actual post-exposure query.
    pub software_gain: Option<u32>,
    pub source: &'static str,
}

pub fn iso_plan(model_id: u32, primary: u32, base: u32, bitmap: Option<u32>, requested: u32) -> Result<IsoPlan> {
    let model = catalog::lookup(model_id).context("unknown model cannot select ISO")?;
    ensure!(base > 0 && base <= 65535 && requested > 0 && requested <= 65535, "invalid base/requested ISO");
    let direct = primary & (1 << 14) != 0;
    let available = if direct { catalog::direct_iso_values(model_id, bitmap.context("direct ISO requires live CS78 bitmap")?) } else { model.iso.clone() };
    ensure!(available.contains(&requested), "ISO {requested} is not advertised by {}: {:?}", model.name, available);
    let gain = (primary & (1 << 17) != 0).then_some(u32::from(requested > base));
    // FUN_10251660 uses integer division and clamps a zero software factor to one.
    let software_gain = if direct { None } else { Some(((requested / base) / if gain == Some(1) {2} else {1}).max(1)) };
    Ok(IsoPlan { requested_iso:requested, base_iso:base, direct_iso:direct, gain_selector:gain, software_gain,
        source: if direct { "live CS78 bitmap" } else { "Capture One model table + live base/gain capability" } })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn h25_four_iso_settings_preserve_sensor_data_contract() {
        for (iso,gain,software) in [(50,0,1),(100,1,1),(200,1,2),(400,1,4)] {
            let p=iso_plan(0x50,0x1b82b6ff,50,None,iso).unwrap();
            assert_eq!(p.gain_selector,Some(gain)); assert_eq!(p.software_gain,Some(software)); assert!(!p.direct_iso);
        }
        assert!(iso_plan(0x50,0x1b82b6ff,50,None,800).is_err());
        assert!(iso_plan(0x42,0x00163bbf,50,None,200).is_err());
    }
    #[test]
    fn direct_iso_requires_live_mask_and_known_model() {
        assert!(iso_plan(0x52,1<<14,50,None,50).is_err());
        assert!(iso_plan(0x52,1<<14,50,Some(0),50).is_err());
        assert!(iso_plan(0x123456,1<<14,50,Some(512),50).is_err());
        let direct=iso_plan(0x52,1<<14,50,Some(512),50).unwrap();
        assert!(direct.direct_iso); assert_eq!(direct.software_gain,None);
    }
    #[test]
    fn agent_and_transfer_route_are_capabilities_not_marketing_names() {
        let h=CapturePolicy::from_live(0x50,0x1b82b6ff,1);
        assert!(h.require_capture().is_ok()); assert_eq!(h.begin_transfer_command,Some(0x81));
        assert!(h.retransmission_advertised); assert!(!h.retransmission_implemented);
        let l=CapturePolicy::from_live(0x42,0x00163bbf,0);
        assert!(l.require_capture().is_ok()); assert_eq!(l.private_header_bytes,0); assert!(!l.completion_status_poll);
        assert!(CapturePolicy::from_live(0x50,0x1b82b6ff,1<<8).require_capture().is_err());
        assert!(CapturePolicy::from_live(0x52,0,0).require_capture().is_ok());
        assert!(!CapturePolicy::from_live(0x50,1<<4,1).legacy_hardware_wb_supported);
        let wb=CapturePolicy::from_live(0x52,0,1<<4);
        assert!(wb.legacy_hardware_wb_supported); assert!(wb.require_capture().is_ok());
        assert!(!CapturePolicy::from_live(0x52,0,(1<<8)|(1<<4)).legacy_hardware_wb_supported);
        assert!(CapturePolicy::from_live(0x52,0,(1<<2)|(1<<12)).require_capture().is_ok());
    }
}
