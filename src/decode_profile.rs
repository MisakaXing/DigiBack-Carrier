//! Camera-specific decoding plans. This module describes support stages and
//! checks the live geometry; it never enables a camera, sends I/O, or aliases
//! an unimplemented model to a LightPhase/H25 decoder.
use crate::{device::Device, registry};
use serde::{Deserialize, Serialize};
use std::sync::OnceLock;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RawLayout {
    pub width: u32,
    pub height: u32,
    pub sample_bytes: u8,
    pub wire_byte_order: String,
    pub host_byte_order: String,
    pub packet_header_bytes: u8,
    pub packet_bytes: u32,
    pub crop: [u32; 4],
    pub cfa: String,
    pub display_flip: Option<u8>,
    pub geometry_source: String,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ModelDecodeProfile {
    pub provider: String,
    pub model_id: Option<u32>,
    pub sdk_model_type: Option<u32>,
    pub model: String,
    pub parent_model_id: Option<u32>,
    pub firewire_registration: String,
    #[serde(default)]
    pub provider_filter_bit: Option<u8>,
    pub transport_route: String,
    pub capture_implementation: String,
    pub raw_layout: Option<RawLayout>,
    pub calibration_route: String,
    pub calibration_binding: String,
    pub white_balance_route: String,
    pub color_resources: Vec<String>,
    pub evidence: Vec<String>,
}
#[derive(Deserialize)]
struct Catalog { profiles: Vec<ModelDecodeProfile> }
pub fn catalog() -> &'static [ModelDecodeProfile] {
    static CATALOG: OnceLock<Vec<ModelDecodeProfile>> = OnceLock::new();
    CATALOG.get_or_init(|| serde_json::from_str::<Catalog>(include_str!("../profiles/decoder-coverage.json"))
        .expect("embedded decoder coverage manifest").profiles)
}
pub fn phase_one_profile(model_id: u32) -> Option<&'static ModelDecodeProfile> {
    catalog().iter().find(|p| p.provider == "phase-one-csr" && p.model_id == Some(model_id))
}
pub fn leaf_name_profile(name: &str) -> Option<&'static ModelDecodeProfile> {
    let identified = registry::lookup_leaf_model_name(name)?;
    catalog().iter().find(|p| p.provider == "leaf-sbp2" && p.model == identified.name)
}
pub fn leaf_profile(sdk_model_type: u32) -> Option<&'static ModelDecodeProfile> {
    catalog().iter().find(|p| p.provider == "leaf-sbp2" && p.sdk_model_type == Some(sdk_model_type))
}

/// The native CS38 rule selects 1/2/3/4 bytes by the sole nonzero byte's
/// position. It does NOT establish bit depth, CFA, compression, or byte order.
pub fn sample_bytes_from_format(format: u32) -> Option<u8> {
    let mut found = None;
    for index in 0..4 {
        if (format >> (index * 8)) & 0xff != 0 {
            if found.is_some() { return None; }
            found = Some(index as u8 + 1);
        }
    }
    found
}
#[derive(Debug, Clone, Serialize)]
pub struct LiveGeometry {
    pub width: u32,
    pub height: u32,
    pub pixel_format_word: u32,
    pub sample_bytes_from_format: Option<u8>,
    pub sensor_bytes: Option<u64>,
    pub enhanced_mode: bool,
    pub legacy_packet_header_bytes: Option<u8>,
    pub maximum_packet_bytes: u32,
    pub maximum_speed_enum: u32,
}
#[derive(Debug, Clone, Serialize)]
pub struct DecodePlan {
    pub provider: String,
    pub model: String,
    pub model_id: Option<u32>,
    pub serial: Option<String>,
    pub profile: Option<ModelDecodeProfile>,
    pub live_geometry: Option<LiveGeometry>,
    pub runtime_transport_route: String,
    pub raw_capture_ready: bool,
    pub reason: String,
    pub calibration_status: String,
}

/// Pure planning: preserves the existing live capability gate and additionally
/// checks the exact implemented geometry. A catalog entry never grants capture.
pub fn plan_for_device(device: &Device) -> DecodePlan {
    let profile = if device.provider == "phase-one-csr" {
        device.model_id.and_then(phase_one_profile)
    } else if device.provider == "leaf-sbp2" {
        device.leaf_identity.as_ref().and_then(|i| i.sdk_model_type).and_then(leaf_profile)
            .or_else(|| leaf_name_profile(&device.model))
    } else { None };
    let live_geometry = device.capabilities.as_ref().map(|c| {
        let bytes = sample_bytes_from_format(c.pixel_format);
        let dimensions_valid = c.raw_width > 0 && c.raw_height > 0
            && c.raw_width <= 32768 && c.raw_height <= 32768
            && u64::from(c.raw_width) * u64::from(c.raw_height) <= 200_000_000;
        LiveGeometry {
            width: c.raw_width, height: c.raw_height, pixel_format_word: c.pixel_format,
            sample_bytes_from_format: bytes,
            sensor_bytes: if dimensions_valid {
                bytes.map(|b| u64::from(c.raw_width) * u64::from(c.raw_height) * u64::from(b))
            } else { None },
            enhanced_mode: c.enhanced_mode,
            legacy_packet_header_bytes: (!c.enhanced_mode).then_some(if c.cap44 & (1 << 23) != 0 { 4 } else { 0 }),
            maximum_packet_bytes: c.transfer & 0x00ff_ffff,
            maximum_speed_enum: c.transfer >> 24,
        }
    });
    let runtime_transport_route = if device.provider == "leaf-sbp2" {
        "leaf-sbp2-vendor-cdb"
    } else if device.capture_protocol==Some("enhanced") {
        "phase-one-enhanced-still-cli"
    } else if let Some(g) = live_geometry.as_ref() {
        if g.enhanced_mode { "phase-one-enhanced-still-cli" }
        else if g.legacy_packet_header_bytes == Some(4) { "phase-one-legacy-header4" }
        else { "phase-one-legacy-headerless" }
    } else { "requires-live-protocol-capabilities" }.to_owned();
    let layout_matches = profile.and_then(|p| p.raw_layout.as_ref())
        .zip(live_geometry.as_ref()).is_some_and(|(expected, actual)| {
            actual.width == expected.width && actual.height == expected.height
                && actual.sample_bytes_from_format == Some(expected.sample_bytes)
                && actual.legacy_packet_header_bytes == Some(expected.packet_header_bytes)
                && actual.sensor_bytes.is_some()
                && actual.maximum_packet_bytes >= expected.packet_bytes
        });
    let raw_capture_ready = device.supported && layout_matches
        && profile.is_some_and(|p| p.capture_implementation == "implemented-live-geometry-gated")
        && profile.is_some_and(|p| p.transport_route == runtime_transport_route);
    let reason = if raw_capture_ready {
        "Existing live capability gate and camera-specific implemented layout both pass"
    } else if device.provider == "leaf-sbp2" {
        "Leaf identity is separate from image acquisition; vendor RAW transfer, geometry, calibration and WB are not implemented"
    } else if profile.is_none() {
        "No exact provider/model decoding profile; no fallback to another camera"
    } else if device.capture_protocol==Some("enhanced") {
        "Enhanced still capture can retain image payload and IIB via CLI; full board display capture is unverified"
    } else if device.provider == "phase-one-csr" && device.model_id == Some(0x52) {
        "P25 native IIQ file decoding is available. Live FireWire geometry, packet layout and calibration association still require verification"
    } else if profile.is_some_and(|p| p.raw_layout.is_none()) {
        "Model recognized, but RAW layout and capture state machine are not implemented; live geometry alone cannot establish CFA/crop/calibration"
    } else if !layout_matches {
        "Live geometry/protocol does not match this camera's implemented RAW layout"
    } else {
        "Existing device live capability gate did not pass"
    }.to_owned();
    DecodePlan {
        provider: device.provider.clone(), model: device.model.clone(), model_id: device.model_id,
        serial: device.serial.clone(), profile: profile.cloned(), live_geometry,
        runtime_transport_route, raw_capture_ready, reason,
        calibration_status: if device.serial.is_some() {
            "Requires independently verified serial/calibration-ID/length-bound calibration; a model profile alone is insufficient"
        } else { "No serial identity; per-body calibration cannot be selected" }.into(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn every_catalog_model_has_a_separate_stage_plan() {
        assert_eq!(catalog().len(), 99);
        for model in registry::models() {
            let p = phase_one_profile(model.model_id).expect("missing Phase One model route");
            assert_eq!(p.model, model.name);
            assert_eq!(p.parent_model_id, model.parent_model_id);
            assert_eq!(p.firewire_registration == "exact-driver-id", model.firewire_driver_declared);
            if !matches!(model.model_id, 0x42 | 0x50) { assert!(p.raw_layout.is_none()); }
        }
        for model in registry::leaf_models() {
            assert_eq!(leaf_name_profile(&model.name).unwrap().model, model.name);
            if let Some(id) = model.sdk_model_type {
                let p = leaf_profile(id).expect("missing Leaf model route");
                assert_eq!(p.model, model.name);
                assert!(p.raw_layout.is_none());
                assert_eq!(p.capture_implementation, "not-implemented");
            }
        }
    }
    #[test]
    fn format_width_does_not_confuse_adc_bits_or_multi_byte_flags() {
        assert_eq!(sample_bytes_from_format(0x40), Some(1));
        assert_eq!(sample_bytes_from_format(0x4000), Some(2));
        assert_eq!(sample_bytes_from_format(0x400000), Some(3));
        assert_eq!(sample_bytes_from_format(0x40000000), Some(4));
        assert_eq!(sample_bytes_from_format(0), None);
        assert_eq!(sample_bytes_from_format(0x4040), None);
    }
    #[test]
    fn identifiers_remain_namespaced_and_only_observed_layouts_are_filled() {
        assert!(phase_one_profile(1).is_none());
        assert!(phase_one_profile(0x10483).is_none());
        assert!(leaf_profile(0x50).is_none());
        let lp = phase_one_profile(0x42).unwrap().raw_layout.as_ref().unwrap();
        let h25 = phase_one_profile(0x50).unwrap().raw_layout.as_ref().unwrap();
        assert_eq!((lp.width, lp.height, lp.packet_header_bytes), (3120,2060,0));
        assert_eq!((h25.width, h25.height, h25.packet_header_bytes), (4134,5488,4));
        assert!(phase_one_profile(0x44).unwrap().raw_layout.is_none());
    }
    #[test]
    fn live_geometry_cannot_enable_unimplemented_or_mismatched_models() {
        let bytes = include!("../fixtures/h25-cc001193-rom.rs");
        let words = bytes.chunks_exact(4).map(|b| u32::from_be_bytes(b.try_into().unwrap())).collect();
        let rom = crate::device::Device::identify("fixture", phaseone_rom(words), 0).unwrap();
        let mut d = rom;
        d.supported = true;
        d.capabilities = Some(crate::device::Capabilities {
            cap44: 1 << 23, cap48: 1, transfer: 0x02001000,
            raw_width: 4134, raw_height: 5488, pixel_format: 0x4000,
            base_iso: 50, gain_word: 0, enhanced_mode: false,
            emcsr_compatibility_mapping: false,
        });
        assert!(plan_for_device(&d).raw_capture_ready);
        d.capabilities.as_mut().unwrap().raw_width -= 2;
        assert!(!plan_for_device(&d).raw_capture_ready);
        d.capabilities.as_mut().unwrap().raw_width = 4134;
        d.capabilities.as_mut().unwrap().enhanced_mode = true;
        assert!(!plan_for_device(&d).raw_capture_ready);
        d.capabilities.as_mut().unwrap().enhanced_mode = false;
        d.model_id = Some(0x44);
        assert!(!plan_for_device(&d).raw_capture_ready);
    }
    fn phaseone_rom(words: Vec<u32>) -> crate::rom::Rom {
        crate::rom::Rom::from_words(words).unwrap()
    }

}
