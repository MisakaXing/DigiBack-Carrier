//! Independent buffer-fill stream decoder. Never uses the PPB event parser.
//!
//! Board UAPI event_iso_interrupt_mc: LE ISO header, opaque payload, 0..3 pad,
//! LE reception trailer. Chunks are capacity boundaries, not packet boundaries.
use anyhow::{ensure, Context, Result};
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct McPacket {
    pub index: usize,
    pub offset: usize,
    pub record_bytes: Vec<u8>,
    pub header_word: u32,
    pub data_length: u16,
    pub tag: u8,
    pub channel: u8,
    pub tcode: u8,
    pub sy: u8,
    pub payload: Vec<u8>,
    pub padding: Vec<u8>,
    pub trailer_word: u32,
    pub transfer_status: u16,
    pub event_code: u8,
    pub speed: u8,
    pub timestamp: u16,
    pub cycle_seconds: u8,
    pub cycle_count: u16,
}

/// One finite, linear mapping, never recycled. Invalid input poisons the decoder
/// rather than searching for plausible headers in pixel data.
pub struct McStreamDecoder {
    capacity: usize,
    max_payload: usize,
    completed: usize,
    parsed: usize,
    records: usize,
    pending: Vec<u8>,
    fault: Option<String>,
}
impl McStreamDecoder {
    pub fn new(capacity: usize, max_payload: usize) -> Result<Self> {
        ensure!(capacity > 0, "empty MC stream capacity");
        ensure!(
            (1..=65535).contains(&max_payload),
            "invalid MC wire payload bound"
        );
        Ok(Self {
            capacity,
            max_payload,
            completed: 0,
            parsed: 0,
            records: 0,
            pending: Vec::new(),
            fault: None,
        })
    }
    pub fn completed(&self) -> usize {
        self.completed
    }
    pub fn parsed(&self) -> usize {
        self.parsed
    }
    pub fn records(&self) -> usize {
        self.records
    }
    pub fn pending(&self) -> &[u8] {
        &self.pending
    }
    pub fn fault(&self) -> Option<&str> {
        self.fault.as_deref()
    }
    pub fn invalidate(&mut self, reason: impl Into<String>) {
        if self.fault.is_none() {
            self.fault = Some(reason.into());
        }
    }
    /// Bytes must be ONLY the newly completed [start,end) range. Receiving a
    /// partial header/payload/trailer is normal; it is retained until completed.
    pub fn push_completed(&mut self, start: usize, bytes: &[u8]) -> Result<Vec<McPacket>> {
        let result = self.push_inner(start, bytes);
        if let Err(ref e) = result {
            self.invalidate(format!("{e:#}"));
        }
        result
    }
    fn push_inner(&mut self, start: usize, bytes: &[u8]) -> Result<Vec<McPacket>> {
        ensure!(self.fault.is_none(), "MC decoder invalid: {:?}", self.fault);
        ensure!(
            start == self.completed,
            "noncontiguous/replayed MC completed range"
        );
        let end = start
            .checked_add(bytes.len())
            .context("MC completed overflow")?;
        ensure!(end <= self.capacity, "MC completed exceeds finite mapping");
        self.pending.extend_from_slice(bytes);
        self.completed = end;
        let mut consumed = 0;
        let mut packets = Vec::new();
        while self.pending.len() - consumed >= 4 {
            let b = &self.pending[consumed..];
            let header = u32::from_le_bytes(b[..4].try_into().unwrap());
            let length = (header >> 16) as usize;
            let channel = ((header >> 8) & 63) as u8;
            let tcode = ((header >> 4) & 15) as u8;
            ensure!(channel == 0, "MC record is not channel0");
            ensure!(tcode == 10, "MC record has non-ISO tcode {tcode}");
            ensure!(
                length <= self.max_payload,
                "MC wire payload exceeds configured bound"
            );
            let padded = (length + 3) & !3;
            let size = padded + 8;
            if b.len() < size {
                break;
            }
            let trailer = u32::from_le_bytes(b[4 + padded..size].try_into().unwrap());
            validate_mc_trailer(trailer)?;
            let cycle = (trailer & 8191) as u16;
            ensure!(cycle < 8000, "MC reception cycleCount out of range");
            packets.push(McPacket {
                index: self.records + packets.len(),
                offset: self.parsed + consumed,
                record_bytes: b[..size].to_vec(),
                header_word: header,
                data_length: length as u16,
                tag: ((header >> 14) & 3) as u8,
                channel,
                tcode,
                sy: (header & 15) as u8,
                payload: b[4..4 + length].to_vec(),
                padding: b[4 + length..4 + padded].to_vec(),
                trailer_word: trailer,
                transfer_status: (trailer >> 16) as u16,
                event_code: ((trailer >> 16) & 31) as u8,
                speed: ((trailer >> 21) & 7) as u8,
                timestamp: trailer as u16,
                cycle_seconds: ((trailer >> 13) & 7) as u8,
                cycle_count: cycle,
            });
            consumed += size;
        }
        self.pending.drain(..consumed);
        self.parsed += consumed;
        self.records += packets.len();
        Ok(packets)
    }
    /// Optional final-stream assertion. Stopping mid-record is evidence, not a
    /// short/truncated packet to hand to the frame writer.
    pub fn require_record_boundary(&self) -> Result<()> {
        ensure!(self.fault.is_none(), "MC decoder invalid: {:?}", self.fault);
        ensure!(
            self.pending.is_empty(),
            "MC stream ends in an incomplete record ({} bytes)",
            self.pending.len()
        );
        Ok(())
    }
}

fn validate_mc_trailer(trailer: u32) -> Result<()> {
    // OHCI 1.1 §10.6.1.1 Fig10-11: buffer-fill trailer status IS valid,
    // unlike PPB's undefined timestamp high16. Fig10-7/Table3-2 give event
    // bits0..4, speed bits5..7, dead bit11. Keep all run/active snapshot bits.
    // Fresh primary evidence: evidence/vt6315-status-review/OHCI-1.1-official.txt.
    let status = trailer >> 16;
    ensure!(
        status & 31 == 0x11,
        "MC receive event error: status={status:#06x}"
    );
    ensure!(
        status & (1 << 11) == 0,
        "MC context dead: status={status:#06x}"
    );
    ensure!(
        (status >> 5) & 7 == 2,
        "MC packet speed is not diagnostic S400: status={status:#06x}"
    );
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    fn record(payload: &[u8], status: u16) -> Vec<u8> {
        let word = ((payload.len() as u32) << 16) | (1 << 14) | (10 << 4) | 3;
        let mut b = word.to_le_bytes().to_vec();
        b.extend_from_slice(payload);
        b.resize(4 + (payload.len() + 3) / 4 * 4, 0xee);
        b.extend_from_slice(&((u32::from(status) << 16) | (2 << 13) | 7999).to_le_bytes());
        b
    }
    #[test]
    fn every_possible_split_retains_header_payload_pad_and_trailer() {
        let raw = record(&[0x40, 0, 0, 1, 0x12], 0x8451);
        for split in 0..=raw.len() {
            let mut d = McStreamDecoder::new(raw.len(), 4096).unwrap();
            let mut p = d.push_completed(0, &raw[..split]).unwrap();
            if split < raw.len() {
                assert!(p.is_empty(), "split={split}");
            }
            p.extend(d.push_completed(split, &raw[split..]).unwrap());
            assert_eq!(p.len(), 1);
            assert_eq!(p[0].payload, [0x40, 0, 0, 1, 0x12]);
            assert_eq!(p[0].padding, [0xee; 3]);
            assert_eq!(p[0].record_bytes, raw);
            assert_eq!((p[0].header_word, p[0].tag, p[0].sy), (0x000540a3, 1, 3));
            assert_eq!(
                (p[0].event_code, p[0].speed, p[0].transfer_status),
                (0x11, 2, 0x8451)
            );
            assert_eq!((p[0].cycle_seconds, p[0].cycle_count), (2, 7999));
            d.require_record_boundary().unwrap();
        }
    }
    #[test]
    fn nominal4104_records_cross4096_chunks_without_ppb_slot_assumptions() {
        let payload: Vec<_> = (0..4096).map(|i| (i % 251) as u8).collect();
        let raw = record(&payload, 0x51).repeat(3);
        let mut d = McStreamDecoder::new(raw.len(), 4096).unwrap();
        let mut packets = Vec::new();
        for (i, c) in raw.chunks(4096).enumerate() {
            packets.extend(d.push_completed(i * 4096, c).unwrap());
        }
        assert_eq!(packets.len(), 3);
        for (i, p) in packets.iter().enumerate() {
            assert_eq!(p.offset, 4104 * i);
            assert_eq!(p.index, i);
            assert_eq!(p.payload, payload);
        }
        assert_eq!(d.completed(), raw.len());
        assert_eq!(d.parsed(), raw.len());
    }
    #[test]
    fn partial_flush_never_emits_truncated_packet_or_reads_uncompleted_a5() {
        let raw = record(&[7; 4096], 0x51);
        let mut d = McStreamDecoder::new(8192, 4096).unwrap();
        assert!(d.push_completed(0, &raw[..4096]).unwrap().is_empty());
        assert_eq!(d.pending().len(), 4096);
        assert!(d.require_record_boundary().is_err());
        // A FLUSH exposes the final8 bytes; no next image/chunk is required.
        assert_eq!(
            d.push_completed(4096, &raw[4096..]).unwrap()[0].payload,
            [7; 4096]
        );
        assert!(d.pending().is_empty());
        assert_eq!(d.completed(), 4104);
    }
    #[test]
    fn malformed_or_error_record_poisoning_prevents_pixel_resync() {
        for status in [0x005d, 0x0005, 0x0851, 0x0031] {
            let raw = record(&[1, 2, 3], status);
            let mut d = McStreamDecoder::new(256, 4096).unwrap();
            assert!(d.push_completed(0, &raw).is_err());
            assert!(d.fault().is_some());
            assert!(d.push_completed(raw.len(), &record(&[0; 4], 0x51)).is_err());
        }
        for word in [
            (5000u32 << 16) | 0xa0,
            (4 << 16) | (1 << 8) | 0xa0,
            (4 << 16) | 0x90,
        ] {
            let mut d = McStreamDecoder::new(8192, 4096).unwrap();
            assert!(d.push_completed(0, &word.to_le_bytes()).is_err());
        }
    }
    #[test]
    fn finite_capacity_and_reset_never_allow_replay_or_ring_wrap() {
        let raw = record(&[1, 2, 3], 0x51);
        let mut d = McStreamDecoder::new(raw.len(), 4096).unwrap();
        d.push_completed(0, &raw).unwrap();
        assert!(d.push_completed(0, &raw).is_err());
        let mut d = McStreamDecoder::new(raw.len() - 1, 4096).unwrap();
        assert!(d.push_completed(0, &raw).is_err());
        let mut d = McStreamDecoder::new(256, 4096).unwrap();
        d.push_completed(0, &raw[..5]).unwrap();
        d.invalidate("BUS_RESET");
        assert!(d.push_completed(5, &raw[5..]).is_err());
        assert_eq!(d.records(), 0);
    }
}
