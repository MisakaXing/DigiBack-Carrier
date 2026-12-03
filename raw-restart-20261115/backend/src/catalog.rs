//! Versioned identity catalog. Recognition never implies a supported acquisition agent.
//! Tables were re-extracted from the original C1 9.0.1 DLL/INF on 2026-11-17.
use serde::{Deserialize, Serialize};
use std::sync::OnceLock;

pub const SOURCE_SHA256: &str = "40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99";
pub const SCOPE: &str = "Capture One 9.0.1 Phase One CSR catalog; not current Capture One or hardware capture certification";

#[derive(Debug, Clone, Deserialize, Serialize)]
pub struct Model {
    pub model_id: u32,
    pub name: String,
    pub iso: Vec<u32>,
    /// Native model row +32/+36/+40. Hardware connection defaults, not scene AWB.
    #[serde(default)]
    pub factory_white_balance: [f32;3],
    #[serde(default)]
    pub parent_model_id: Option<u32>,
    #[serde(default)]
    pub firewire_driver_declared: bool,
}
#[derive(Deserialize)]
struct Alias { model_id: u32, parent_id: u32, name: String }
#[derive(Deserialize)]
struct RawModel { #[serde(flatten)] model: Model, record_hex: String }
#[derive(Deserialize)]
struct Table { source_sha256: String, models: Vec<RawModel>, aliases: Vec<Alias> }
#[derive(Deserialize)]
struct Driver { model_id: u32, factory_reset: bool }
#[derive(Deserialize)]
struct PhaseOneDriver { devices: Vec<Driver> }
#[derive(Deserialize)]
struct Drivers { phase_one_inf: PhaseOneDriver }

pub fn models() -> &'static [Model] {
    static MODELS: OnceLock<Vec<Model>> = OnceLock::new();
    MODELS.get_or_init(|| {
        let table: Table = serde_json::from_str(include_str!("../profiles/models-captureone9.json")).expect("embedded model table");
        assert_eq!(table.source_sha256, SOURCE_SHA256);
        let drivers: Drivers = serde_json::from_str(include_str!("../profiles/firewire-drivers-captureone9.json")).expect("embedded INF");
        let mut models: Vec<_> = table.models.into_iter().filter(|m| !matches!(m.model.model_id, 1 | 0xffffff)).map(|mut raw|{
            assert_eq!(raw.record_hex.len(),96,"native model row size");
            let values=std::array::from_fn(|channel|{
                let offset=32+channel*4;
                let bytes=std::array::from_fn(|n|u8::from_str_radix(&raw.record_hex[(offset+n)*2..(offset+n)*2+2],16).expect("model row hex"));
                let value=f32::from_le_bytes(bytes);
                assert!(value.is_finite() && value>f32::EPSILON,"valid factory WB");
                value
            });
            raw.model.factory_white_balance=values;
            raw.model
        }).collect();
        for alias in table.aliases {
            let parent = models.iter().find(|m| m.model_id == alias.parent_id).expect("alias parent");
            let iso=parent.iso.clone();
            let factory_white_balance=parent.factory_white_balance;
            models.push(Model { model_id: alias.model_id, name: alias.name, iso, factory_white_balance, parent_model_id: Some(alias.parent_id), firewire_driver_declared: false });
        }
        for model in &mut models {
            model.firewire_driver_declared = drivers.phase_one_inf.devices.iter().any(|d| !d.factory_reset && d.model_id == model.model_id);
        }
        models
    })
}

pub fn lookup(model_id: u32) -> Option<&'static Model> {
    models().iter().find(|m| m.model_id == model_id)
}

/// A Leaf SBP-2 protocol version must never be interpreted as a Phase One model.
pub fn lookup_unit(specifier: u32, version: u32) -> Option<&'static Model> {
    (specifier == 0xe058).then(|| lookup(version)).flatten()
}

#[derive(Deserialize)]
struct IsoRow { mask: u32, iso: u32 }
#[derive(Deserialize)]
struct IsoTable { source_sha256: String, rows: Vec<IsoRow> }

/// Original 1022ffd0: high bit chooses a table bank; H10-11M/H101 add 0x48000.
pub fn direct_iso_values(model_id: u32, bitmap: u32) -> Vec<u32> {
    static TABLE: OnceLock<IsoTable> = OnceLock::new();
    let table = TABLE.get_or_init(|| {
        let t: IsoTable = serde_json::from_str(include_str!("../profiles/firewire-direct-iso-captureone9.json")).expect("embedded ISO bitmap");
        assert_eq!(t.source_sha256, SOURCE_SHA256);
        t
    });
    let bitmap = if matches!(model_id & 0xfffff, 0x46 | 0x47) { bitmap | 0x48000 } else { bitmap };
    table.rows.iter().filter(|r| bitmap & (r.mask | 0x80000000) == r.mask).map(|r| r.iso).collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn complete_physical_catalog_and_inf_coverage() {
        assert_eq!(models().len(), 60);
        assert_eq!(models().iter().filter(|m| m.firewire_driver_declared).count(), 55);
        let ids: std::collections::BTreeSet<_> = models().iter().map(|m|m.model_id).collect();
        assert_eq!(ids.len(), 60);
        assert!(lookup(1).is_none()); assert!(lookup(0xffffff).is_none());
        for m in models() {
            assert_eq!(lookup_unit(0xe058,m.model_id).unwrap().name, m.name);
            assert!(lookup_unit(0x609e,m.model_id).is_none());
            if let Some(parent) = m.parent_model_id { assert_eq!(m.iso, lookup(parent).unwrap().iso); assert_eq!(m.factory_white_balance,lookup(parent).unwrap().factory_white_balance); }
        }
    }
    #[test]
    fn hardware_wb_defaults_are_model_specific_native_float_bits() {
        assert_eq!(lookup(0x42).unwrap().factory_white_balance,[1.25,1.,1.6]);
        assert_eq!(lookup(0x50).unwrap().factory_white_balance,[1.97,1.,2.54]);
        assert_eq!(lookup(0x61).unwrap().factory_white_balance,[1.24,1.,2.35]);
        assert_eq!(lookup(0x100061).unwrap().factory_white_balance,[1.24,1.,2.35]);
    }
    #[test]
    fn direct_iso_bank_is_not_merged_with_static_list() {
        assert_eq!(direct_iso_values(0x50, 1 << 9), vec![50]);
        assert!(direct_iso_values(0x50, 0).is_empty());
        assert_ne!(direct_iso_values(0x50, 1 << 9), direct_iso_values(0x50, (1 << 9) | (1 << 31)));
        assert!(!direct_iso_values(0x46, 0).is_empty());
    }
}
