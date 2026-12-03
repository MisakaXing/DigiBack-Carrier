use phaseone::{device::Device,registry,rom::{crc16,Rom}};

fn sbp2_rom(texts:Vec<String>)->Rom {
    let mut w:Vec<_>=include!("../fixtures/bb010542-rom.rs").chunks_exact(4)
        .map(|b|u32::from_be_bytes(b.try_into().unwrap())).collect();
    w[22]=0x1200609e;w[23]=0x13010483;
    let n=(w[21]>>16)as usize;w[21]=(w[21]&0xffff0000)|u32::from(crc16(&w[22..22+n]));
    let n=((w[0]>>16)&255)as usize;w[0]=(w[0]&0xffff0000)|u32::from(crc16(&w[1..=n]));
    let mut rom=Rom::from_words(w).unwrap();
    // Detailed device names are independent descriptors. Retain the decoded
    // SBP2 protocol keys; do not reinterpret key13 as a Phase One model ID.
    rom.identity_texts=texts;rom
}

#[test]
fn all_leaf_catalog_names_can_be_resolved_without_using_array_index_as_rom_id() {
    for model in registry::leaf_models() {
        let d=Device::identify("synthetic",sbp2_rom(vec![model.name.clone()]),7).unwrap();
        assert!(d.recognized);assert_eq!(d.model,model.name);assert_eq!(d.provider,"leaf-sbp2");
        assert_eq!(d.identification_level,"model");assert!(d.model_id.is_none());
        assert!(!d.supported);assert!(d.iso_values.is_empty());assert!(d.csr_bases.is_empty());
    }
}

#[test]
fn generic_leaf_provider_does_not_pretend_to_identify_a_specific_model() {
    let d=Device::identify("synthetic",sbp2_rom(vec!["CREO".into(),"LEAF DIGITAL BACK".into()]),7).unwrap();
    assert_eq!(d.provider,"leaf-sbp2");assert_eq!(d.identification_level,"provider");
    assert!(!d.recognized);assert!(d.model_id.is_none());assert!(d.csr_bases.is_empty());
}

#[test]
fn unrelated_sbp2_storage_does_not_become_a_camera() {
    let d=Device::identify("synthetic",sbp2_rom(vec!["WD".into(),"External HDD".into()]),7).unwrap();
    assert_eq!(d.identification_level,"unknown");assert!(d.provider.is_empty());assert!(!d.recognized);
}
