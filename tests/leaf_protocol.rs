#[path = "../src/leaf_protocol.rs"]
mod leaf_protocol;
use leaf_protocol::*;

fn descriptor(prefix: &[u8; 4], revision: u8) -> [u8; 128] {
    let mut b = [0u8; 128];
    b[..4].copy_from_slice(prefix);
    b[4] = revision;
    b
}

#[test]
fn only_explicit_identity_property_keys_can_be_encoded() {
    for property in IdentityProperty::ALL {
        let p = property_read_plan(property);
        assert_eq!(&p.request_data[..4], &[0, 0, 0, 0]);
        assert_eq!(p.request_data.len(), 36);
        assert_eq!(p.request_cdb, [0x0f, 0x11, 0, 0, 36, 0]);
        assert_eq!(p.response_cdb, [0x28, 0, 0, 0, 64, 0]);
        assert_eq!(
            IdentityProperty::try_from(property.key()).unwrap(),
            property
        );
        assert_eq!(p.request_data[4 + property.key().len()], 0);
    }
    for key in [
        "firmware",
        "power",
        "camera_type\0",
        "camera_type ",
        "CAMERA_TYPE",
        "",
    ] {
        assert!(IdentityProperty::try_from(key).is_err());
    }
}

#[test]
fn response_has_exact_size_and_unknown_header_is_preserved() {
    let mut reply = [0x71u8; 64];
    reply[32..36].copy_from_slice(b"AT80");
    let parsed = parse_property_response(&reply).unwrap();
    assert_eq!(parsed.header, [0x71; 32]);
    assert_eq!(&parsed.value[..4], b"AT80");
    assert!(parse_property_response(&reply[..63]).is_err());
    assert!(parse_property_response(&[0; 65]).is_err());
}

#[test]
fn modern_prefix_uses_original_sdk_type_and_revision_gate() {
    for (prefix, id) in [
        (b"AT80", 36),
        (b"AM56", 29),
        (b"AM40", 35),
        (b"RF12", 38),
        (b"TF65", 26),
        (b"AS54", 15),
    ] {
        for revision in [b'A', b'B', b'C', b'M', b'N', b'O'] {
            let identity = parse_identity_128(&descriptor(prefix, revision)).unwrap();
            assert_eq!(identity.sdk_model_type, Some(id));
        }
        for revision in [0, b'D', b'P', b'a'] {
            assert_eq!(
                parse_identity_128(&descriptor(prefix, revision))
                    .unwrap()
                    .sdk_model_type,
                None
            );
        }
    }
    assert_eq!(
        parse_identity_128(&descriptor(b"YYYY", b'A'))
            .unwrap()
            .sdk_model_type,
        Some(23)
    );
    assert_eq!(
        parse_identity_128(&descriptor(b"WHAT", b'A'))
            .unwrap()
            .sdk_model_type,
        None
    );
}

#[test]
fn aptus17_does_not_accept_modern_revision_c_or_o() {
    assert_eq!(
        parse_identity_128(&descriptor(b"AP17", b'A'))
            .unwrap()
            .sdk_model_type,
        Some(11)
    );
    assert_eq!(
        parse_identity_128(&descriptor(b"AP17", b'N'))
            .unwrap()
            .sdk_model_type,
        Some(11)
    );
    assert_eq!(
        parse_identity_128(&descriptor(b"AP17", b'C'))
            .unwrap()
            .sdk_model_type,
        None
    );
    assert_eq!(
        parse_identity_128(&descriptor(b"AP17", b'O'))
            .unwrap()
            .sdk_model_type,
        None
    );
}

#[test]
fn missing_duplicate_and_truncated_identity_are_rejected() {
    assert!(parse_identity_128(&[0; 127]).is_err());
    assert!(parse_identity_128(&[0; 129]).is_err());
    let reply = PropertyReply {
        header: [0; 32],
        value: [0; 32],
    };
    assert!(identity_from_properties(&[(IdentityProperty::CameraType, reply.clone())]).is_err());
    assert!(identity_from_properties(&[
        (IdentityProperty::CameraType, reply.clone()),
        (IdentityProperty::CameraType, reply)
    ])
    .is_err());
}

#[test]
fn property_composition_respects_original_offsets_and_binary_values() {
    let mut camera = PropertyReply {
        header: [3; 32],
        value: [0; 32],
    };
    camera.value[..4].copy_from_slice(b"AM22");
    let mut revision = PropertyReply {
        header: [9; 32],
        value: [0; 32],
    };
    revision.value[0] = b'B';
    let mut serial = PropertyReply {
        header: [2; 32],
        value: [0; 32],
    };
    serial.value[..11].copy_from_slice(b"01234567890");
    let identity = identity_from_properties(&[
        (IdentityProperty::CameraType, camera),
        (IdentityProperty::SerialRevision, revision),
        (IdentityProperty::CameraBodySerial, serial),
    ])
    .unwrap();
    assert_eq!(identity.sdk_model_type, Some(32));
    assert_eq!(identity.camera_body_serial.as_deref(), Some("01234567890"));
    assert_eq!(identity.serial_revision, b'B');
}

#[test]
fn old_firewire_serial_parser_variants_follow_original_revision_rules() {
    for (prefix, id, revisions) in [
        (b"CMOS", 4, b"ABMN0".as_slice()),
        (b"FW_C", 4, b"ABMN0".as_slice()),
        (b"VA06", 5, b"AM".as_slice()),
        (b"VA11", 6, b"AM".as_slice()),
        (b"VA22", 7, b"ABCMNO".as_slice()),
        (b"V11P", 8, b"A".as_slice()),
        (b"VA17", 9, b"AM".as_slice()),
        (b"VA04", 10, b"A".as_slice()),
        (b"AP17", 11, b"ABMN".as_slice()),
        (b"AP22", 12, b"ABMN".as_slice()),
        (b"AP75", 13, b"ABMN".as_slice()),
        (b"AP65", 14, b"ABMN".as_slice()),
    ] {
        for revision in 0u8..=127 {
            let result = parse_identity_128(&descriptor(prefix, revision)).unwrap();
            assert_eq!(
                result.sdk_model_type,
                if revisions.contains(&revision) {
                    Some(id)
                } else {
                    None
                },
                "prefix {:?}, revision {}",
                prefix,
                revision
            );
        }
    }
}

#[test]
fn recovered_firewire_sdk_model_types_cover_4_through_38_without_array_indices() {
    let samples = [
        (b"CMOS", b'A'),
        (b"VA06", b'A'),
        (b"VA11", b'A'),
        (b"VA22", b'A'),
        (b"V11P", b'A'),
        (b"VA17", b'A'),
        (b"VA04", b'A'),
        (b"AP17", b'A'),
        (b"AP22", b'A'),
        (b"AP75", b'A'),
        (b"AP65", b'A'),
        (b"AS54", b'A'),
        (b"AS65", b'A'),
        (b"AS75", b'A'),
        (b"AF54", b'A'),
        (b"AF65", b'A'),
        (b"AF75", b'A'),
        (b"RF75", b'A'),
        (b"AT75", b'A'),
        (b"YYYY", b'A'),
        (b"AT65", b'A'),
        (b"RF10", b'A'),
        (b"TF65", b'A'),
        (b"AT10", b'A'),
        (b"AT54", b'A'),
        (b"AM56", b'A'),
        (b"AM33", b'A'),
        (b"AM28", b'A'),
        (b"AM22", b'A'),
        (b"AR10", b'A'),
        (b"AT40", b'A'),
        (b"AM40", b'A'),
        (b"AT80", b'A'),
        (b"AR80", b'A'),
        (b"RF12", b'A'),
    ];
    let actual: Vec<_> = samples
        .into_iter()
        .map(|(prefix, rev)| {
            parse_identity_128(&descriptor(prefix, rev))
                .unwrap()
                .sdk_model_type
                .unwrap()
        })
        .collect();
    assert_eq!(actual, (4..=38).collect::<Vec<_>>());
}
