//! Register descriptor codec reconstructed from CaptureCore FUN_10222d40.
//! Source evidence lives in this restart's capturecore session, not old code.
use anyhow::{ensure, Result};
use serde::Serialize;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub struct Descriptor {
    pub encoded: u32,
    pub group: u8,
    pub offset: u16,
    pub shift: u8,
    pub width: u8,
}

impl Descriptor {
    pub fn decode(encoded: u32) -> Result<Self> {
        let d = Self {
            encoded,
            group: ((encoded >> 16) & 0x3f) as u8,
            offset: encoded as u16,
            shift: ((encoded >> 22) & 31) as u8,
            width: ((encoded >> 27) + 1) as u8,
        };
        ensure!(
            u16::from(d.shift) + u16::from(d.width) <= 32,
            "descriptor exceeds one quadlet"
        );
        ensure!(d.offset % 4 == 0, "unaligned descriptor offset");
        Ok(d)
    }
    pub fn mask(self) -> u32 {
        if self.width == 32 {
            u32::MAX
        } else {
            (1u32 << self.width) - 1
        }
    }
    pub fn extract(self, word: u32) -> u32 {
        (word >> self.shift) & self.mask()
    }
    pub fn merge(self, previous: u32, value: u32) -> Result<u32> {
        ensure!(
            value & !self.mask() == 0,
            "descriptor value does not fit field"
        );
        Ok((previous & !(self.mask() << self.shift)) | (value << self.shift))
    }
    /// ROM keys 0x78/79/7a correspond to descriptor groups 0x38/39/3a.
    pub fn address(self, rom_offsets: &std::collections::BTreeMap<u8, u64>) -> Result<u64> {
        let base = rom_offsets
            .get(&(self.group | 0x40))
            .ok_or_else(|| anyhow::anyhow!("missing ROM CSR group {:02x}", self.group))?;
        let address = base
            .checked_add(u64::from(self.offset))
            .ok_or_else(|| anyhow::anyhow!("CSR overflow"))?;
        ensure!(address < (1u64 << 48), "CSR exceeds 48-bit bus address");
        Ok(address)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn native_window_descriptor_keeps_high_half() {
        let d = Descriptor::decode(0x7839010c).unwrap();
        assert_eq!((d.group, d.offset, d.shift, d.width), (0x39, 0x10c, 0, 16));
        assert_eq!(d.merge(0xabcd0007, 4133).unwrap(), 0xabcd1025);
        assert_eq!(d.extract(0xabcd1025), 4133);
    }
    #[test]
    fn full_word_seed_and_byte_host_present() {
        let full = Descriptor::decode(0xf8390200).unwrap();
        assert_eq!(full.width, 32);
        assert_eq!(full.merge(u32::MAX, 0).unwrap(), 0);
        let byte = Descriptor::decode(0x38380024).unwrap();
        assert_eq!(byte.width, 8);
        assert_eq!(byte.merge(0x12345600, 1).unwrap(), 0x12345601);
    }
    #[test]
    fn field_overflow_is_rejected() {
        assert!(Descriptor::decode(0x78390104)
            .unwrap()
            .merge(0, 65536)
            .is_err());
        assert!(Descriptor::decode(0xfff90104).is_err());
    }
    #[test]
    fn address_comes_from_rom() {
        let offsets = [(0x79, 0xfffff0002000u64)].into_iter().collect();
        assert_eq!(
            Descriptor::decode(0x78390104)
                .unwrap()
                .address(&offsets)
                .unwrap(),
            0xfffff0002104
        );
        assert!(Descriptor::decode(0x78380104)
            .unwrap()
            .address(&offsets)
            .is_err());
    }
}
