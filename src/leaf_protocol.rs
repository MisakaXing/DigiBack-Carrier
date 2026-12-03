//! Recovered Leaf SBP2 identity read-property codec. Pure bytes only; no I/O.
//! LeafSDK.dll SHA256 072ab9b9...bb83c20, original FUN_10227bf0.
use anyhow::{ensure, Result};
use serde::Serialize;

pub const PROPERTY_REQUEST_BYTES: usize = 36;
pub const PROPERTY_RESPONSE_BYTES: usize = 64;
pub const IDENTITY_BYTES: usize = 128;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum IdentityProperty {
    CameraType,
    SerialRevision,
    CameraBodySerial,
}
impl IdentityProperty {
    pub const COMMON: [Self; 2] = [Self::CameraType, Self::SerialRevision];
    pub const ALL: [Self; 3] = [
        Self::CameraType,
        Self::SerialRevision,
        Self::CameraBodySerial,
    ];
    pub fn key(self) -> &'static str {
        match self {
            Self::CameraType => "camera_type",
            Self::SerialRevision => "serial_revision",
            Self::CameraBodySerial => "camera_body_serial",
        }
    }
    pub fn identity_range(self) -> std::ops::Range<usize> {
        match self {
            Self::CameraType => 0..4,
            Self::SerialRevision => 4..5,
            Self::CameraBodySerial => 5..16,
        }
    }
}
impl TryFrom<&str> for IdentityProperty {
    type Error = anyhow::Error;
    fn try_from(key: &str) -> Result<Self> {
        Self::ALL
            .into_iter()
            .find(|p| p.key() == key)
            .ok_or_else(|| anyhow::anyhow!("not a whitelisted Leaf identity property: {key}"))
    }
}

/// Logical read: original SDK sends this property selector, then reads a reply.
/// The initial four bytes are native original zero serialized as BE32.
pub fn encode_property_read(property: IdentityProperty) -> [u8; PROPERTY_REQUEST_BYTES] {
    let mut data = [0u8; PROPERTY_REQUEST_BYTES];
    let name = property.key().as_bytes();
    data[4..4 + name.len()].copy_from_slice(name);
    data
}

#[derive(Debug, Clone, Serialize)]
pub struct PropertyReadPlan {
    pub property: IdentityProperty,
    pub request_cdb: [u8; 6],
    pub request_data: Vec<u8>,
    pub response_cdb: [u8; 6],
    pub response_bytes: usize,
    pub timeout_ms: u32,
}
/// Original vendor scanner CDBs; they are not standard SCSI READ(10).
/// This plan does not establish Linux transport/session or hardware validation.
pub fn property_read_plan(property: IdentityProperty) -> PropertyReadPlan {
    PropertyReadPlan {
        property,
        request_cdb: [0x0f, 0x11, 0, 0, 36, 0],
        request_data: encode_property_read(property).to_vec(),
        response_cdb: [0x28, 0, 0, 0, 64, 0],
        response_bytes: 64,
        timeout_ms: 3000,
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct PropertyReply {
    /// Retained verbatim: original status/magic interpretation is unestablished.
    pub header: [u8; 32],
    pub value: [u8; 32],
}
pub fn parse_property_response(bytes: &[u8]) -> Result<PropertyReply> {
    ensure!(
        bytes.len() == PROPERTY_RESPONSE_BYTES,
        "Leaf property reply must be exactly 64 bytes"
    );
    Ok(PropertyReply {
        header: bytes[..32].try_into().unwrap(),
        value: bytes[32..].try_into().unwrap(),
    })
}

#[derive(Debug, Clone, Serialize)]
pub struct LeafIdentity {
    pub camera_type_raw: [u8; 4],
    pub camera_type_text: Option<String>,
    pub serial_revision: u8,
    pub camera_body_serial: Option<String>,
    pub sdk_model_type: Option<u32>,
    pub model_resolution: String,
}

// FUN_1003ed20 factory field +0xc is confirmed by original vtable+0x54
// FUN_1025e470. It is not the unrelated sensor/type field +8 or name-array index.
const MODERN_PREFIXES: &[([u8; 4], u32)] = &[
    (*b"AS54", 15),
    (*b"AS65", 16),
    (*b"AS75", 17),
    (*b"AF54", 18),
    (*b"AF65", 19),
    (*b"AF75", 20),
    (*b"RF75", 21),
    (*b"AT75", 22),
    (*b"YYYY", 23),
    (*b"AT65", 24),
    (*b"RF10", 25),
    (*b"TF65", 26),
    (*b"AT10", 27),
    (*b"AT54", 28),
    (*b"AM56", 29),
    (*b"AM33", 30),
    (*b"AM28", 31),
    (*b"AM22", 32),
    (*b"AR10", 33),
    (*b"AT40", 34),
    (*b"AM40", 35),
    (*b"AT80", 36),
    (*b"AR80", 37),
    (*b"RF12", 38),
];

pub fn parse_identity_128(bytes: &[u8]) -> Result<LeafIdentity> {
    ensure!(
        bytes.len() == IDENTITY_BYTES,
        "Leaf identity must be exactly 128 bytes"
    );
    let camera_type_raw: [u8; 4] = bytes[..4].try_into().unwrap();
    let revision = bytes[4];
    let modern_revision = matches!(revision, b'A' | b'B' | b'C' | b'M' | b'N' | b'O');
    let classic_revision = matches!(revision, b'A' | b'B' | b'M' | b'N');
    let classic_type = match &camera_type_raw {
        b"CMOS" | b"FW_C" if matches!(revision, b'A' | b'B' | b'M' | b'N' | b'0') => Some(4),
        b"VA06" if matches!(revision, b'A' | b'M') => Some(5),
        b"VA11" if matches!(revision, b'A' | b'M') => Some(6),
        b"VA22" if modern_revision => Some(7),
        b"V11P" if revision == b'A' => Some(8),
        b"VA17" if matches!(revision, b'A' | b'M') => Some(9),
        b"VA04" if revision == b'A' => Some(10),
        b"AP17" if classic_revision => Some(11),
        b"AP22" if classic_revision => Some(12),
        b"AP75" if classic_revision => Some(13),
        b"AP65" if classic_revision => Some(14),
        _ => None,
    };
    let sdk_model_type = if classic_type.is_some() {
        classic_type
    } else if modern_revision {
        MODERN_PREFIXES
            .iter()
            .find(|(p, _)| *p == camera_type_raw)
            .map(|(_, id)| *id)
    } else {
        None
    };
    let camera_type_text = std::str::from_utf8(&camera_type_raw)
        .ok()
        .filter(|s| s.bytes().all(|b| b.is_ascii_graphic()))
        .map(str::to_owned);
    let serial = &bytes[5..16];
    let end = serial.iter().position(|b| *b == 0).unwrap_or(serial.len());
    let camera_body_serial = std::str::from_utf8(&serial[..end])
        .ok()
        .filter(|s| !s.trim().is_empty() && s.bytes().all(|b| b.is_ascii_graphic() || b == b' '))
        .map(|s| s.trim().to_owned());
    Ok(LeafIdentity {
        camera_type_raw,
        camera_type_text,
        serial_revision: revision,
        camera_body_serial,
        sdk_model_type,
        model_resolution: if sdk_model_type.is_some() {
            "original-prefix-and-revision-match"
        } else {
            "unresolved; retain raw identity; no inferred model"
        }
        .into(),
    })
}

/// Build the original zero-initialized descriptor from successful property reads.
/// Reject missing/duplicate base fields. CameraBodySerial is model-specific and
/// optional; callers must not infer that every old Leaf supports that property.
pub fn identity_from_properties(
    properties: &[(IdentityProperty, PropertyReply)],
) -> Result<LeafIdentity> {
    let mut descriptor = [0u8; IDENTITY_BYTES];
    let mut seen = Vec::new();
    for (property, reply) in properties {
        ensure!(!seen.contains(property), "duplicate Leaf identity property");
        seen.push(*property);
        let range = property.identity_range();
        descriptor[range.clone()].copy_from_slice(&reply.value[..range.len()]);
    }
    ensure!(
        IdentityProperty::COMMON.iter().all(|p| seen.contains(p)),
        "camera_type and serial_revision are required"
    );
    parse_identity_128(&descriptor)
}
