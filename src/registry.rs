use serde::{Deserialize, Serialize};
use std::sync::OnceLock;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Model {
    pub model_id: u32,
    pub name: String,
    pub iso: Vec<u32>,
    #[serde(default)]
    pub provider: String,
    #[serde(default)]
    pub family: String,
    #[serde(default)]
    pub parent_model_id: Option<u32>,
    #[serde(default)]
    pub firewire_driver_declared: bool,
}
#[derive(Debug, Deserialize)]
struct Alias {
    model_id: u32,
    parent_id: u32,
    name: String,
}
#[derive(Deserialize)]
struct Table {
    models: Vec<Model>,
    aliases: Vec<Alias>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct FirewireDriverModel {
    pub model_id: u32,
    pub pnp_id: String,
    pub driver_name: String,
    pub factory_reset: bool,
}
#[derive(Deserialize)]
struct PhaseOneDriver {
    devices: Vec<FirewireDriverModel>,
}
#[derive(Deserialize)]
struct FirewireDrivers {
    phase_one_inf: PhaseOneDriver,
}
pub fn firewire_driver_models() -> &'static [FirewireDriverModel] {
    static DRIVERS: OnceLock<Vec<FirewireDriverModel>> = OnceLock::new();
    DRIVERS.get_or_init(|| {
        let t: FirewireDrivers = serde_json::from_str(include_str!("../profiles/firewire-drivers-captureone9.json"))
            .expect("embedded FireWire driver manifest");
        t.phase_one_inf.devices
    })
}

fn phase_one_family(id: u32) -> &'static str {
    match id {
        0x42 | 0x44 | 0x46..=0x48 | 0x4a | 0x50 => "legacy-h-lightphase",
        0x4c => "powerphase-fx",
        0x51..=0x68 => "p-series",
        0x70..=0x86 => "iq-series",
        0x1070..=0x1080 => "ixa-aerial",
        0x2071..=0x2086 => "ixu-aerial",
        0x6a => "uwone",
        _ => "unknown",
    }
}

pub fn models() -> &'static [Model] {
    static MODELS: OnceLock<Vec<Model>> = OnceLock::new();
    MODELS.get_or_init(|| {
        let t: Table = serde_json::from_str(include_str!("../profiles/models-captureone9.json"))
            .expect("embedded model table");
        // Native table terminators describe no physical camera. Keep them out
        // of the public recognized model list, including the factory-reset ID.
        let mut models: Vec<_> = t.models.into_iter()
            .filter(|m| m.model_id != 1 && m.model_id != 0xffffff)
            .map(|mut m| {
                m.provider = "phase-one-csr".into();
                m.family = phase_one_family(m.model_id).into();
                m.firewire_driver_declared = firewire_driver_models().iter().any(|d| d.model_id == m.model_id);
                m
            }).collect();
        for a in t.aliases {
            let iso = models
                .iter()
                .find(|m| m.model_id == a.parent_id)
                .map(|m| m.iso.clone())
                .unwrap_or_default();
            models.push(Model {
                model_id: a.model_id,
                name: a.name,
                iso,
                provider: "phase-one-csr".into(),
                family: if a.model_id & 0xf00000 == 0x100000 { "mamiya-m" } else { "leaf-credo" }.into(),
                parent_model_id: Some(a.parent_id),
                firewire_driver_declared: firewire_driver_models().iter().any(|d| d.model_id == a.model_id),
            });
        }
        models
    })
}
pub fn lookup(id: u32) -> Option<&'static Model> {
    models()
        .iter()
        .find(|m| m.model_id == id && id != 1 && id != 0xffffff)
}

/// Device IDs are namespaced by the FireWire unit specifier. A Leaf SBP-2
/// unit's 0x13 field is a protocol version, not a Phase One model number.
pub fn lookup_unit(specifier_id: u32, model_id: u32) -> Option<&'static Model> {
    (specifier_id == 0x00e058).then(|| lookup(model_id)).flatten()
}

/// Match actual IDs in the shipped Windows FireWire INF files. This identifies
/// the transport provider; the shared Leaf ID cannot identify an Aptus model.
pub fn provider_from_pnp_id(id: &str) -> Option<&'static str> {
    let id = id.trim();
    if id.eq_ignore_ascii_case("SBP2\\CREO&LEAF_DIGITAL_BACK&CmdSetId104d8") {
        return Some("leaf-sbp2");
    }
    firewire_driver_models().iter()
        .any(|d| d.pnp_id.eq_ignore_ascii_case(id))
        .then_some("phase-one-csr")
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LeafModel {
    pub name: String,
    pub provider: String,
    pub family: String,
    /// Source array location only. This is deliberately not called model_id:
    /// the hardware/SDK protocol's numeric identity is not inferred from it.
    pub sdk_name_table_index: u32,
    /// Public model type recovered from the native serial-parser +0x54 slot.
    /// This differs from both the array position and internal sensor type.
    pub sdk_model_type: Option<u32>,
    /// None means the per-device ISO query is not established, not zero ISOs.
    pub iso: Option<Vec<u32>>,
}

#[derive(Deserialize)]
struct LeafTable {
    models: Vec<LeafModel>,
}

pub fn leaf_models() -> &'static [LeafModel] {
    static LEAF_MODELS: OnceLock<Vec<LeafModel>> = OnceLock::new();
    LEAF_MODELS.get_or_init(|| {
        let t: LeafTable = serde_json::from_str(include_str!("../profiles/leaf-models-captureone9.json"))
            .expect("embedded Leaf SDK model names");
        t.models
    })
}

fn leaf_model_key(name: &str) -> String {
    let name = name.split_whitespace().collect::<Vec<_>>().join(" ").to_ascii_uppercase();
    name.strip_prefix("LEAF ").or_else(|| name.strip_prefix("MAMIYA "))
        .unwrap_or(&name).to_owned()
}

/// Match a complete model name returned by a read-only device/SDK identity
/// query. No fuzzy prefix, substring, numeric index or raw-file model guessing.
pub fn lookup_leaf_model_name(name: &str) -> Option<&'static LeafModel> {
    let key = leaf_model_key(name);
    leaf_models().iter().find(|m| leaf_model_key(&m.name) == key)
}

pub fn lookup_leaf_model_type(model_type: u32) -> Option<&'static LeafModel> {
    leaf_models().iter().find(|m| m.sdk_model_type == Some(model_type))
}
