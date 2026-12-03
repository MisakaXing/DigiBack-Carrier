//! IEEE 1212 configuration ROM validation. No device model assumptions.
use anyhow::{bail, ensure, Result};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
pub const CSR_REGISTER_BASE: u64 = 0xffff_f000_0000;
pub const CONFIG_ROM_BASE: u64 = CSR_REGISTER_BASE + 0x400;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Entry {
    pub quadlet: usize,
    pub key: u8,
    pub entry_type: u8,
    pub key_id: u8,
    pub value: u32,
    pub target_quadlet: Option<usize>,
    pub csr_address: Option<u64>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Directory {
    pub quadlet: usize,
    pub entries: Vec<Entry>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CrcBlock {
    pub quadlet: usize,
    pub length_quadlets: usize,
    pub expected: u16,
    pub calculated: u16,
    pub kind: String,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct UnitIdentity {
    pub directory_quadlet: usize,
    pub vendor: Option<u32>,
    pub model: Option<u32>,
    pub specifier: Option<u32>,
    pub version: Option<u32>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Identity {
    pub guid: u64,
    pub vendor: Option<u32>,
    pub model: Option<u32>,
    pub units: Vec<UnitIdentity>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CsrOffset {
    pub directory_quadlet: usize,
    pub entry_quadlet: usize,
    pub key_id: u8,
    pub value: u32,
    pub address: u64,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Rom {
    pub wire_bytes: Vec<u8>,
    pub quadlets: Vec<u32>,
    pub bus_info_length: usize,
    pub root_quadlet: usize,
    pub blocks: Vec<CrcBlock>,
    pub directories: Vec<Directory>,
    pub identity: Identity,
    pub csr_offsets: Vec<CsrOffset>,
}
/// CRC-16 used by IEEE 1212 ROM blocks, processing each quadlet MSB first.
pub fn crc16(quadlets: &[u32]) -> u16 {
    let mut crc = 0u16;
    for &word in quadlets {
        for shift in (0..8).rev().map(|n| n * 4) {
            let sum = ((crc >> 12) ^ ((word >> shift) as u16)) & 15;
            crc = (crc << 4) ^ (sum << 12) ^ (sum << 5) ^ sum;
        }
    }
    crc
}
impl Rom {
    /// Parse bytes as transmitted on the IEEE 1394 bus (big endian quadlets).
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        ensure!(
            bytes.len() % 4 == 0,
            "ROM byte length is not quadlet aligned"
        );
        let words = bytes
            .chunks_exact(4)
            .map(|q| u32::from_be_bytes(q.try_into().unwrap()))
            .collect();
        Self::from_quadlets(words)
    }
    /// GET_INFO copies the kernel's CPU-endian config_rom[] directly.
    pub fn from_cdev_native_bytes(bytes: &[u8]) -> Result<Self> {
        ensure!(
            bytes.len() % 4 == 0,
            "cdev ROM byte length is not quadlet aligned"
        );
        Self::from_quadlets(
            bytes
                .chunks_exact(4)
                .map(|q| u32::from_ne_bytes(q.try_into().unwrap()))
                .collect(),
        )
    }
    pub fn from_quadlets(quadlets: Vec<u32>) -> Result<Self> {
        ensure!(
            quadlets.len() >= 6 && quadlets.len() <= 1024,
            "extended configuration ROM length must be 6..1024 quadlets"
        );
        let info_len = (quadlets[0] >> 24) as usize;
        let crc_len = ((quadlets[0] >> 16) & 255) as usize;
        ensure!(
            info_len >= 4 && 1 + info_len < quadlets.len(),
            "invalid bus information length"
        );
        ensure!(
            crc_len >= info_len && 1 + crc_len <= quadlets.len(),
            "invalid bus information CRC span"
        );
        ensure!(quadlets[1] == 0x3133_3934, "ROM bus name is not IEEE 1394");
        let expected = quadlets[0] as u16;
        let calculated = crc16(&quadlets[1..1 + crc_len]);
        ensure!(
            expected == calculated,
            "bus information CRC mismatch: {expected:04x} != {calculated:04x}"
        );
        let guid = ((quadlets[3] as u64) << 32) | quadlets[4] as u64;
        ensure!(guid != 0 && guid != u64::MAX, "invalid GUID");
        let root = 1 + info_len;
        let mut blocks = vec![CrcBlock {
            quadlet: 0,
            length_quadlets: crc_len,
            expected,
            calculated,
            kind: "bus_info".into(),
        }];
        let mut dirs = BTreeMap::new();
        let mut seen = BTreeMap::new();
        let mut active = BTreeSet::new();
        visit(
            &quadlets,
            root,
            true,
            &mut dirs,
            &mut blocks,
            &mut seen,
            &mut active,
        )?;
        let directories: Vec<Directory> = dirs.into_values().collect();
        let root_dir = directories.iter().find(|d| d.quadlet == root).unwrap();
        let get = |d: &Directory, k: u8| {
            d.entries
                .iter()
                .find(|e| e.entry_type == 0 && e.key_id == k)
                .map(|e| e.value)
        };
        let units = root_dir
            .entries
            .iter()
            .filter(|e| e.entry_type == 3 && e.key_id == 0x11)
            .filter_map(|e| {
                directories
                    .iter()
                    .find(|d| Some(d.quadlet) == e.target_quadlet)
            })
            .map(|d| UnitIdentity {
                directory_quadlet: d.quadlet,
                vendor: get(d, 3),
                model: get(d, 0x17),
                specifier: get(d, 0x12),
                version: get(d, 0x13),
            })
            .collect();
        let identity = Identity {
            guid,
            vendor: get(root_dir, 3),
            model: get(root_dir, 0x17),
            units,
        };
        let csr_offsets = directories
            .iter()
            .flat_map(|d| {
                d.entries.iter().filter_map(move |e| {
                    e.csr_address.map(|address| CsrOffset {
                        directory_quadlet: d.quadlet,
                        entry_quadlet: e.quadlet,
                        key_id: e.key_id,
                        value: e.value,
                        address,
                    })
                })
            })
            .collect();
        let wire_bytes = quadlets.iter().flat_map(|q| q.to_be_bytes()).collect();
        Ok(Self {
            wire_bytes,
            quadlets,
            bus_info_length: info_len,
            root_quadlet: root,
            blocks,
            directories,
            identity,
            csr_offsets,
        })
    }
    pub fn identity(&self) -> &Identity {
        &self.identity
    }
    pub fn directories(&self) -> &[Directory] {
        &self.directories
    }
    pub fn csr_offsets(&self) -> &[CsrOffset] {
        &self.csr_offsets
    }
}
fn visit(
    words: &[u32],
    at: usize,
    is_dir: bool,
    dirs: &mut BTreeMap<usize, Directory>,
    blocks: &mut Vec<CrcBlock>,
    seen: &mut BTreeMap<usize, bool>,
    active: &mut BTreeSet<usize>,
) -> Result<()> {
    ensure!(
        at < words.len(),
        "ROM reference outside captured ROM at quadlet {at}"
    );
    ensure!(
        !active.contains(&at),
        "cyclic ROM directory reference at {at}"
    );
    if let Some(prior) = seen.get(&at) {
        ensure!(
            *prior == is_dir,
            "ROM block referenced as both leaf and directory"
        );
        return Ok(());
    }
    ensure!(seen.len() < 1024, "too many ROM blocks");
    let len = (words[at] >> 16) as usize;
    let end = at
        .checked_add(1 + len)
        .ok_or_else(|| anyhow::anyhow!("ROM block overflow"))?;
    ensure!(
        end <= words.len(),
        "ROM block at {at} extends beyond captured ROM"
    );
    let expected = words[at] as u16;
    let calculated = crc16(&words[at + 1..end]);
    ensure!(
        expected == calculated,
        "ROM block CRC mismatch at {at}: {expected:04x} != {calculated:04x}"
    );
    blocks.push(CrcBlock {
        quadlet: at,
        length_quadlets: len,
        expected,
        calculated,
        kind: if is_dir { "directory" } else { "leaf" }.into(),
    });
    seen.insert(at, is_dir);
    active.insert(at);
    if is_dir {
        let mut entries = Vec::with_capacity(len);
        for i in at + 1..end {
            let key = (words[i] >> 24) as u8;
            let entry_type = key >> 6;
            let key_id = key & 63;
            let value = words[i] & 0xffffff;
            let target = if entry_type >= 2 {
                ensure!(value != 0, "zero ROM reference at {i}");
                let target = i
                    .checked_add(value as usize)
                    .ok_or_else(|| anyhow::anyhow!("ROM reference overflow"))?;
                if target <= at || target < end {
                    bail!("ROM reference at {i} points inside its directory")
                }
                visit(words, target, entry_type == 3, dirs, blocks, seen, active)?;
                Some(target)
            } else {
                None
            };
            let csr_address = if entry_type == 1 {
                Some(CSR_REGISTER_BASE + (value as u64) * 4)
            } else {
                None
            };
            entries.push(Entry {
                quadlet: i,
                key,
                entry_type,
                key_id,
                value,
                target_quadlet: target,
                csr_address,
            });
        }
        dirs.insert(
            at,
            Directory {
                quadlet: at,
                entries,
            },
        );
    }
    active.remove(&at);
    Ok(())
}
#[cfg(test)]
pub(crate) fn fixture() -> Vec<u32> {
    let mut w = vec![
        0, 0x31333934, 0xf000a002, 0x00e05800, 0x008405ae, 0, 0x0300e058, 0xd1000001, 0,
        0x1200a02d, 0x13000100, 0x54000100,
    ];
    w[0] = 0x04040000 | crc16(&w[1..5]) as u32;
    w[5] = 0x00020000 | crc16(&w[6..8]) as u32;
    w[8] = 0x00030000 | crc16(&w[9..12]) as u32;
    w
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn known_crc_vector() {
        assert_eq!(crc16(&[0x31333934]), 0x0f72);
    }
    #[test]
    fn parse_native_and_wire_identity_and_base() {
        let w = fixture();
        let wire: Vec<u8> = w.iter().flat_map(|q| q.to_be_bytes()).collect();
        let native: Vec<u8> = w.iter().flat_map(|q| q.to_ne_bytes()).collect();
        let r = Rom::parse(&wire).unwrap();
        assert_eq!(r.identity.guid, 0x00e05800008405ae);
        assert_eq!(r.identity.units[0].specifier, Some(0xa02d));
        assert_eq!(r.csr_offsets[0].address, CSR_REGISTER_BASE + 0x400);
        assert_eq!(
            Rom::from_cdev_native_bytes(&native).unwrap().wire_bytes,
            wire
        );
    }
    #[test]
    fn rejects_crc_bad_offsets_and_truncation() {
        let mut w = fixture();
        w[2] ^= 1;
        assert!(Rom::from_quadlets(w).is_err());
        let mut w = fixture();
        w[7] = 0xd1ffffff;
        w[5] = 0x00020000 | crc16(&w[6..8]) as u32;
        assert!(Rom::from_quadlets(w).is_err());
        let mut w = fixture();
        w.pop();
        assert!(Rom::from_quadlets(w).is_err());
        let mut w = fixture();
        w[11] ^= 1;
        assert!(Rom::from_quadlets(w).is_err());
    }
}
