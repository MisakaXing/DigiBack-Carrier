//! IEEE 1212 words are numeric host u32; files are explicitly wire big endian.
use anyhow::{bail, ensure, Context, Result};
use serde::Serialize;
use std::collections::{BTreeMap, HashSet};

pub const CSR_BASE: u64 = 0xffff_f000_0000;

pub fn crc16(words: &[u32]) -> u16 {
    let mut crc = 0u16;
    for word in words {
        for nibble in (0..8).rev() {
            let shift = nibble * 4;
            let t = ((u32::from(crc) >> 12) ^ (word >> shift)) & 15;
            crc = ((u32::from(crc) << 4) ^ (t << 12) ^ (t << 5) ^ t) as u16;
        }
    }
    crc
}

#[derive(Debug, Clone, Serialize)]
pub struct Leaf {
    pub index: usize,
    pub words: Vec<u32>,
    pub text: Option<String>,
}
#[derive(Debug, Clone, Serialize)]
pub struct Entry {
    pub index: usize,
    pub key: u8,
    pub value: u32,
    pub target: Option<usize>,
    pub describes_key: Option<u8>,
    pub leaf: Option<Leaf>,
    pub directory: Option<Box<Directory>>,
}
#[derive(Debug, Clone, Serialize)]
pub struct Directory {
    pub index: usize,
    pub entries: Vec<Entry>,
}
#[derive(Debug, Clone, Serialize)]
pub struct Unit {
    pub specifier_id: Option<u32>,
    pub model_id: Option<u32>,
    pub csr_bases: BTreeMap<String, u64>,
    pub directory: Directory,
}
#[derive(Debug, Clone, Serialize)]
pub struct Rom {
    pub guid: String,
    pub vendor_oui: u32,
    pub bus_options: u32,
    pub bus_info_length: usize,
    pub crc_length: usize,
    pub crc_valid: bool,
    pub serial: Option<String>,
    pub identity_texts: Vec<String>,
    pub units: Vec<Unit>,
    pub root: Directory,
    pub words: Vec<u32>,
}

fn block(words: &[u32], at: usize) -> Result<&[u32]> {
    let header = *words.get(at).context("ROM block header outside ROM")?;
    let end = at
        .checked_add(1 + (header >> 16) as usize)
        .context("ROM length overflow")?;
    let data = words.get(at + 1..end).context("truncated ROM block")?;
    ensure!(
        crc16(data) == header as u16,
        "CRC mismatch in ROM block at quadlet {at}"
    );
    Ok(data)
}

fn directory(
    words: &[u32],
    at: usize,
    stack: &mut HashSet<usize>,
    budget: &mut usize,
) -> Result<Directory> {
    ensure!(
        stack.len() < 32 && stack.insert(at),
        "ROM directory cycle or excessive depth"
    );
    let payload = block(words, at)?;
    ensure!(
        *budget > payload.len(),
        "ROM directory traversal budget exceeded"
    );
    *budget -= payload.len() + 1;
    let mut entries = Vec::new();
    let mut previous = None;
    for (offset, word) in payload.iter().enumerate() {
        let index = at + 1 + offset;
        let key = (word >> 24) as u8;
        let value = word & 0xff_ffff;
        let mut e = Entry {
            index,
            key,
            value,
            target: None,
            describes_key: previous,
            leaf: None,
            directory: None,
        };
        if key >> 6 >= 2 {
            let delta = ((value << 8) as i32) >> 8;
            let target = index as i64 + i64::from(delta);
            ensure!(
                target >= 0 && (target as usize) < words.len(),
                "ROM relative pointer outside ROM"
            );
            let target = target as usize;
            e.target = Some(target);
            if key >> 6 == 3 {
                e.directory = Some(Box::new(directory(words, target, stack, budget)?));
            } else {
                let data = block(words, target)?;
                ensure!(*budget > data.len(), "ROM leaf traversal budget exceeded");
                *budget -= data.len() + 1;
                let text = if key == 0x81 && data.len() >= 2 && data[0..2] == [0, 0] {
                    let bytes: Vec<u8> = data[2..].iter().flat_map(|x| x.to_be_bytes()).collect();
                    let end = bytes.iter().rposition(|x| *x != 0).map_or(0, |p| p + 1);
                    Some(
                        std::str::from_utf8(&bytes[..end])
                            .context("invalid ROM text descriptor")?
                            .to_owned(),
                    )
                } else {
                    None
                };
                e.leaf = Some(Leaf {
                    index: target,
                    words: data.to_vec(),
                    text,
                });
            }
        }
        entries.push(e);
        previous = Some(key);
    }
    stack.remove(&at);
    Ok(Directory { index: at, entries })
}

fn immediate(dir: &Directory, key: u8) -> Result<Option<u32>> {
    let values: Vec<_> = dir
        .entries
        .iter()
        .filter(|e| e.key == key)
        .map(|e| e.value)
        .collect();
    ensure!(values.len() <= 1, "duplicate ROM key 0x{key:02x}");
    Ok(values.first().copied())
}

fn unit(dir: &Directory) -> Result<Unit> {
    let mut csr_bases = BTreeMap::new();
    let nested: Vec<_> = dir
        .entries
        .iter()
        .filter(|e| e.key == 0xfe)
        .filter_map(|e| e.directory.as_deref())
        .collect();
    ensure!(nested.len() <= 1, "ambiguous nested FE CSR directory");
    for (key, name) in [
        (0x78, "TSCSR"),
        (0x79, "ISCSR"),
        (0x7a, "CSCSR"),
        (0x7b, "FCSR"),
        (0x7c, "DLACSR"),
        (0x7d, "Feedback"),
        (0x41, "CPLD1"),
        (0x42, "PAVR"),
        (0x43, "UAVR"),
        (0x44, "EMCSR"),
    ] {
        let found = match nested.first() {
            Some(n) => immediate(n, key)?,
            None => None,
        };
        let value = if found.is_some() {
            found
        } else if key >= 0x78 {
            immediate(dir, key)?
        } else {
            None
        };
        if let Some(v) = value {
            csr_bases.insert(name.into(), CSR_BASE + 4 * u64::from(v));
        }
    }
    Ok(Unit {
        specifier_id: immediate(dir, 0x12)?,
        model_id: immediate(dir, 0x13)?,
        csr_bases,
        directory: dir.clone(),
    })
}

fn collect(
    dir: &Directory,
    texts: &mut Vec<String>,
    serials: &mut Vec<String>,
    units: &mut Vec<Unit>,
) -> Result<()> {
    for e in &dir.entries {
        if let Some(text) = e.leaf.as_ref().and_then(|l| l.text.as_ref()) {
            texts.push(text.clone());
            if e.describes_key == Some(0x8d)
                && !text.is_empty()
                && text.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
            {
                serials.push(text.clone());
            }
        }
        if let Some(child) = &e.directory {
            if e.key == 0xd1 {
                units.push(unit(child)?);
            }
            collect(child, texts, serials, units)?;
        }
    }
    Ok(())
}

impl Rom {
    pub fn from_wire(bytes: &[u8]) -> Result<Self> {
        ensure!(
            bytes.len() % 4 == 0,
            "wire ROM length is not quadlet aligned"
        );
        Self::from_words(
            bytes
                .chunks_exact(4)
                .map(|b| u32::from_be_bytes(b.try_into().unwrap()))
                .collect(),
        )
    }
    pub fn from_words(words: Vec<u32>) -> Result<Self> {
        ensure!(
            words.len() >= 5 && words.len() <= 65536,
            "ROM size outside bounds"
        );
        ensure!(
            words[1] == 0x31333934,
            "invalid IEEE1394 bus name; expected wire big endian ROM"
        );
        let bus_info_length = (words[0] >> 24) as usize;
        let crc_length = ((words[0] >> 16) & 255) as usize;
        ensure!(
            bus_info_length >= 4 && crc_length >= 4 && crc_length < words.len(),
            "incomplete bus info / CRC coverage"
        );
        ensure!(
            crc16(&words[1..=crc_length]) == words[0] as u16,
            "bus ROM CRC mismatch"
        );
        let root = directory(
            &words,
            bus_info_length + 1,
            &mut HashSet::new(),
            &mut (words.len() * 8),
        )?;
        let mut identity_texts = Vec::new();
        let mut serials = Vec::new();
        let mut units = Vec::new();
        collect(&root, &mut identity_texts, &mut serials, &mut units)?;
        serials.sort();
        serials.dedup();
        let guid_value = (u64::from(words[3]) << 32) | u64::from(words[4]);
        if guid_value == 0 || guid_value == u64::MAX {
            bail!("invalid bus GUID");
        }
        Ok(Self {
            guid: format!("{guid_value:016x}"),
            vendor_oui: (guid_value >> 40) as u32,
            bus_options: words[2],
            bus_info_length,
            crc_length,
            crc_valid: true,
            serial: (serials.len() == 1).then(|| serials[0].clone()),
            identity_texts,
            units,
            root,
            words,
        })
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Register {
    pub csr: u8,
    pub offset: u16,
    pub start: u8,
    pub width: u8,
}
impl Register {
    pub fn decode(d: u32) -> Result<Self> {
        let r = Self {
            csr: ((d >> 16) & 63) as u8,
            offset: d as u16,
            start: ((d >> 22) & 31) as u8,
            width: (((d >> 27) & 31) + 1) as u8,
        };
        ensure!(
            r.offset % 4 == 0 && u16::from(r.start) + u16::from(r.width) <= 32,
            "invalid register descriptor"
        );
        Ok(r)
    }
    pub fn extract(self, word: u32) -> u32 {
        (word >> self.start) & (u32::MAX >> (32 - self.width))
    }
    pub fn replace(self, word: u32, value: u32) -> Result<u32> {
        let mask = u32::MAX >> (32 - self.width);
        ensure!(value & !mask == 0, "register field overflow");
        Ok((word & !(mask << self.start)) | (value << self.start))
    }
}
