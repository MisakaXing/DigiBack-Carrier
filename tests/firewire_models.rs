use phaseone::{device::Device, registry, rom::{crc16, Rom}};
use std::collections::BTreeSet;

fn model_rom(model_id: u32) -> Rom {
    let mut words: Vec<u32> = include!("../fixtures/bb010542-rom.rs")
        .chunks_exact(4).map(|b| u32::from_be_bytes(b.try_into().unwrap())).collect();
    words[23] = 0x13000000 | model_id;
    let count = (words[21] >> 16) as usize;
    words[21] = (words[21] & 0xffff0000) | u32::from(crc16(&words[22..22 + count]));
    let count = ((words[0] >> 16) & 255) as usize;
    words[0] = (words[0] & 0xffff0000) | u32::from(crc16(&words[1..=count]));
    Rom::from_words(words).unwrap()
}

#[test]
fn every_native_model_and_alias_identifies_from_crc_valid_synthetic_rom() {
    let mut ids = BTreeSet::new();
    assert_eq!(registry::models().len(), 60);
    for model in registry::models() {
        assert!(ids.insert(model.model_id), "duplicate model ID");
        let device = Device::identify("synthetic/fw1", model_rom(model.model_id), 9).unwrap();
        assert!(device.recognized, "{} was not identified", model.name);
        assert_eq!(device.model, model.name);
        assert_eq!(device.factory_iso_values, model.iso);
        assert!(!device.supported, "offline identity alone enabled capture");
        assert_eq!(model.provider, "phase-one-csr");
        assert!(!model.family.is_empty());
    }
}

#[test]
fn every_shipped_phase_one_firewire_driver_identity_is_covered_except_reset_mode() {
    assert_eq!(registry::firewire_driver_models().len(), 56);
    for driver in registry::firewire_driver_models() {
        if driver.factory_reset {
            assert_eq!(driver.model_id, 1);
            assert!(registry::lookup(driver.model_id).is_none());
        } else {
            let model = registry::lookup(driver.model_id).expect("driver identity missing from model table");
            assert!(model.firewire_driver_declared);
            assert_eq!(driver.pnp_id, format!("1394\\E058&{:X}", driver.model_id));
        }
    }
    assert!(registry::lookup(0xffffff).is_none());
}

#[test]
fn aliases_inherit_factory_iso_without_losing_their_own_identity() {
    for model in registry::models() {
        if let Some(parent) = model.parent_model_id {
            let native = registry::lookup(parent).unwrap();
            assert_eq!(model.iso, native.iso);
            assert_ne!(model.model_id, native.model_id);
            assert_ne!(model.name, native.name);
        }
    }
    assert_eq!(registry::lookup(0x100061).unwrap().family, "mamiya-m");
    assert_eq!(registry::lookup(0x200070).unwrap().family, "leaf-credo");
}

#[test]
fn providers_and_model_numbers_are_strictly_namespaced() {
    assert!(registry::lookup_unit(0x609e, 0x42).is_none());
    assert_eq!(registry::lookup_unit(0xe058, 0x42).unwrap().name, "LightPhase");
    assert_eq!(registry::provider_from_pnp_id("1394\\E058&200070"), Some("phase-one-csr"));
    assert_eq!(registry::provider_from_pnp_id("sbp2\\creo&leaf_digital_back&cmdsetid104d8"), Some("leaf-sbp2"));
    assert!(registry::provider_from_pnp_id("SBP2\\WD&MY_BOOK_DEVICE&CmdSetId104d8").is_none());
    assert!(registry::provider_from_pnp_id("1394\\E058&999999").is_none());
}

#[test]
fn leaf_names_match_complete_vendor_identity_without_fuzzy_collisions() {
    assert_eq!(registry::leaf_models().len(), 39);
    let mut names = BTreeSet::new();
    for model in registry::leaf_models() {
        assert!(names.insert(&model.name));
        assert_eq!(registry::lookup_leaf_model_name(&model.name).unwrap().name, model.name);
        assert_eq!(model.provider, "leaf-sbp2");
        assert!(model.iso.is_none());
    }
    assert_eq!(registry::lookup_leaf_model_name("  aptus-II   12R ").unwrap().name, "Leaf Aptus-II 12R");
    assert_eq!(registry::lookup_leaf_model_name("DM 40").unwrap().name, "Mamiya DM 40");
    for bad in ["Leaf", "Aptus", "Aptus-II 1", "Aptus-II 12R garbage", "M40", "P25", "12"] {
        assert!(registry::lookup_leaf_model_name(bad).is_none());
    }
}

#[test]
fn leaf_public_model_ids_are_recovered_independently_from_name_positions() {
    let mut ids = BTreeSet::new();
    for model in registry::leaf_models() {
        if let Some(id) = model.sdk_model_type {
            assert!(ids.insert(id), "ambiguous public model ID");
            assert_eq!(registry::lookup_leaf_model_type(id).unwrap().name, model.name);
        }
    }
    assert_eq!(ids, (1..=38).collect());
    assert_eq!(registry::lookup_leaf_model_type(11).unwrap().name, "Leaf Aptus 17");
    assert_eq!(registry::lookup_leaf_model_type(29).unwrap().name, "Mamiya DM 56");
    assert_eq!(registry::lookup_leaf_model_type(36).unwrap().name, "Leaf Aptus-II 12");
    assert_ne!(registry::lookup_leaf_model_type(36).unwrap().sdk_name_table_index, 36);
    assert!(registry::lookup_leaf_model_type(0).is_none());
    assert!(registry::lookup_leaf_model_type(39).is_none());
    assert!(registry::lookup_leaf_model_name("Cantare XY").unwrap().sdk_model_type.is_none());
}
