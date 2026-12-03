#[path = "../src/features.rs"]
mod features;
use features::{direct_iso_values, FeatureSet};

#[test]
fn direct_iso_uses_live_bitmap_and_high_bit_selects_a_different_bank() {
    assert_eq!(direct_iso_values(0x72, 1 << 6), vec![25]);
    assert_eq!(direct_iso_values(0x72, (1 << 31) | (1 << 6)), vec![50]);
    assert_eq!(
        direct_iso_values(0x72, (1 << 9) | (1 << 12) | (1 << 15)),
        vec![50, 100, 200]
    );
    assert_eq!(direct_iso_values(0x72, 0), Vec::<u32>::new());
    assert_eq!(direct_iso_values(0x46, 0), vec![200, 400]);
    assert_eq!(direct_iso_values(0x47, 0), vec![200, 400]);
}

#[test]
fn direct_iso_never_falls_back_to_a_factory_list_or_requires_capture_support() {
    let unknown_bitmap =
        FeatureSet::from_model_and_caps(0x72, &[50, 100, 200], 1 << 14, 1 << 8, Some(35), None);
    assert!(!unknown_bitmap.iso.ready);
    assert!(unknown_bitmap.iso.usable_values.is_empty());
    let live = FeatureSet::from_model_and_caps(
        0x72,
        &[50, 100, 200],
        1 << 14,
        1 << 8,
        Some(35),
        Some((1 << 9) | (1 << 15)),
    );
    assert_eq!(live.protocol, "enhanced");
    assert_eq!(live.iso.usable_values, vec![50, 200]);
    assert_eq!(
        live.iso.options[1].register_value(0xabcd0064).unwrap(),
        0xabcd00c8
    );
    assert!(live.iso.ready);
}

#[test]
fn legacy_hardware_gain_preserves_high_bits_and_flags_software_iso() {
    let h25 =
        FeatureSet::from_model_and_caps(0x50, &[50, 100, 200, 400], 1 << 17, 0, Some(50), None);
    assert_eq!(h25.iso.advertised_values, vec![50, 100, 200, 400]);
    assert_eq!(h25.iso.usable_values, vec![50, 100, 200, 400]);
    assert_eq!(
        h25.iso.options[1].register_value(0xabcd0000).unwrap(),
        0xabcd0001
    );
    assert_eq!(
        h25.iso.options[0].register_value(0xabcd0001).unwrap(),
        0xabcd0000
    );
    assert_eq!(h25.iso.options[2].software_factor, 2);
    assert_eq!(h25.iso.options[3].software_factor, 4);
    assert_eq!(h25.iso.options[2].register_value(0xabcd0000).unwrap(),0xabcd0001);
    assert!(h25.iso.options[0].register_value(0xabcd0002).is_err());
}

#[test]
fn missing_capability_or_unknown_base_does_not_offer_writes() {
    for features in [
        FeatureSet::from_model_and_caps(0x42, &[50, 100], 0, 0, Some(50), None),
        FeatureSet::from_model_and_caps(0x42, &[50, 100], 1 << 17, 0, None, None),
        FeatureSet::from_model_and_caps(0x42, &[50, 100], 1 << 17, 0, Some(0), None),
    ] {
        assert!(!features.iso.ready);
        assert!(features.iso.usable_values.is_empty());
        assert!(features
            .iso
            .options
            .iter()
            .all(|o| o.register_value(0).is_err()));
    }
}

#[test]
fn other_hardware_gates_remain_unimplemented_even_when_advertised() {
    let f = FeatureSet::from_model_and_caps(
        0x72,
        &[],
        (1 << 23) | (1 << 25) | (1 << 26) | (1 << 28) | (1 << 31),
        1 | 2 | (1 << 4) | (1 << 8) | (1 << 12),
        None,
        None,
    );
    for gate in [
        &f.host_capture,
        &f.transfer_status,
        &f.retransmission,
        &f.hardware_white_balance,
        &f.power_mode,
        &f.zero_latency,
        &f.safe_mirror_up,
        &f.sensor_mode,
    ] {
        assert!(gate.hardware_supported);
        assert!(!gate.implemented);
        assert!(!gate.ready);
    }
    assert_eq!(f.power_mode_values, vec![0, 2, 4]);
    let bb01 = FeatureSet::from_model_and_caps(0x42, &[50, 100], 0x00163bbf, 0, Some(50), None);
    assert!(!bb01.hardware_white_balance.hardware_supported);
    assert!(!bb01.power_mode.hardware_supported);
    assert_eq!(bb01.iso.usable_values, vec![50, 100]);
}
