//! File evidence for one finite frame. Sensor bytes remain in wire order.
//! A completed transfer and useful pixel contents are separate observations.
use anyhow::{bail, ensure, Result};
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::fs::{self, File, OpenOptions};
use std::io::Write;
use std::path::Path;

#[derive(Clone, Copy, Debug)]
pub enum PayloadLayout {
    Plain,
    SequenceHeader { tag: u8, mask: u32, first: u32 },
}

#[derive(Debug, Clone, Serialize)]
pub struct FrameFacts {
    pub transport_packets: u64,
    pub transport_bytes: u64,
    pub image_packets: u64,
    pub sensor_bytes: u64,
    pub expected_sensor_bytes: u64,
    pub zero_bytes: u64,
    pub nonzero_bytes: u64,
    pub a5_bytes: u64,
    pub packets_with_long_a5_tail: u64,
    pub transport_complete: bool,
    pub pixel_content: String,
    pub wire_sha256: String,
    pub sensor_sha256: String,
    pub sensor_byte_order: &'static str,
}

pub struct FrameWriter {
    wire: File,
    sensor: File,
    metadata: File,
    wire_hash: Sha256,
    sensor_hash: Sha256,
    facts: FrameFacts,
    layout: PayloadLayout,
    capacity: usize,
    next_sequence: u32,
    next_slot: u64,
}

impl FrameWriter {
    pub fn new(out: &Path, expected: u64, capacity: usize, layout: PayloadLayout) -> Result<Self> {
        ensure!(
            expected > 0 && expected % 2 == 0 && expected <= 512 * 1024 * 1024,
            "invalid sensor size"
        );
        ensure!(
            capacity > 4 && capacity <= 65535 && capacity % 4 == 0,
            "invalid packet capacity"
        );
        fs::create_dir_all(out)?;
        let create = |name: &str| {
            OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(out.join(name))
        };
        let next_sequence = match layout {
            PayloadLayout::Plain => 0,
            PayloadLayout::SequenceHeader { first, .. } => first,
        };
        Ok(Self {
            wire: create("iso-payload.bin")?,
            sensor: create("sensor.u16be.raw")?,
            metadata: create("packets.jsonl")?,
            wire_hash: Sha256::new(),
            sensor_hash: Sha256::new(),
            layout,
            capacity,
            next_sequence,
            next_slot: 0,
            facts: FrameFacts {
                transport_packets: 0,
                transport_bytes: 0,
                image_packets: 0,
                sensor_bytes: 0,
                expected_sensor_bytes: expected,
                zero_bytes: 0,
                nonzero_bytes: 0,
                a5_bytes: 0,
                packets_with_long_a5_tail: 0,
                transport_complete: false,
                pixel_content: "not-assessed".into(),
                wire_sha256: String::new(),
                sensor_sha256: String::new(),
                sensor_byte_order: "big-endian-wire",
            },
        })
    }

    /// Always preserve the received payload and header before validating it.
    pub fn push(&mut self, slot: u64, header: u32, timestamp: u32, payload: &[u8]) -> Result<bool> {
        self.wire.write_all(payload)?;
        self.wire_hash.update(payload);
        self.facts.transport_packets += 1;
        self.facts.transport_bytes += payload.len() as u64;
        writeln!(
            self.metadata,
            "{}",
            serde_json::json!({"slot":slot,"iso_header":header,
            "timestamp":timestamp,"payload_bytes":payload.len(),
            "private_header":if payload.len()>=4{Some(u32::from_be_bytes(payload[..4].try_into().unwrap()))}else{None}})
        )?;
        ensure!(
            slot == self.next_slot,
            "non-contiguous DMA completion slot: expected {}, got {slot}",
            self.next_slot
        );
        self.next_slot += 1;
        ensure!(
            !self.facts.transport_complete,
            "payload after completed sensor frame"
        );
        ensure!(
            payload.len() <= self.capacity && payload.len() % 2 == 0,
            "invalid payload length"
        );
        if payload.is_empty() {
            return Ok(false);
        }
        let body = match self.layout {
            PayloadLayout::Plain => payload,
            PayloadLayout::SequenceHeader { tag, mask, .. } => {
                ensure!(payload.len() >= 4, "truncated private header");
                let word = u32::from_be_bytes(payload[..4].try_into().unwrap());
                if (word >> 24) as u8 != tag {
                    return Ok(false);
                }
                let actual = word & mask;
                // Fresh CaptureCore frame_first_decode/wait_last_frame:
                // sequence 0 and out-of-image packets can be dummy/control;
                // 0xffffff after image data is the end marker.
                if actual == 0xffffff && self.facts.image_packets > 0 {
                    bail!("end marker before the complete sensor frame");
                }
                let expected_packets = self
                    .facts
                    .expected_sensor_bytes
                    .div_ceil((self.capacity - 4) as u64);
                if actual == 0 || u64::from(actual) > expected_packets {
                    return Ok(false);
                }
                if actual != self.next_sequence {
                    bail!(
                        "image sequence mismatch: expected {}, got {actual}",
                        self.next_sequence
                    );
                }
                self.next_sequence = self
                    .next_sequence
                    .checked_add(1)
                    .ok_or_else(|| anyhow::anyhow!("sequence overflow"))?;
                &payload[4..]
            }
        };
        let remaining = (self.facts.expected_sensor_bytes - self.facts.sensor_bytes) as usize;
        let overhead = match self.layout {
            PayloadLayout::Plain => 0,
            _ => 4,
        };
        ensure!(
            body.len() == self.capacity - overhead || body.len() >= remaining,
            "short payload before final sensor bytes"
        );
        let used = &body[..body.len().min(remaining)];
        self.sensor.write_all(used)?;
        self.sensor_hash.update(used);
        self.facts.image_packets += 1;
        self.facts.sensor_bytes += used.len() as u64;
        self.facts.zero_bytes += used.iter().filter(|&&v| v == 0).count() as u64;
        self.facts.nonzero_bytes += used.iter().filter(|&&v| v != 0).count() as u64;
        self.facts.a5_bytes += used.iter().filter(|&&v| v == 0xa5).count() as u64;
        if used.iter().rev().take_while(|&&v| v == 0xa5).count() >= 64 {
            self.facts.packets_with_long_a5_tail += 1;
        }
        self.facts.transport_complete = self.facts.sensor_bytes == self.facts.expected_sensor_bytes;
        Ok(self.facts.transport_complete)
    }

    pub fn facts(&self) -> FrameFacts {
        let mut facts = self.facts.clone();
        facts.wire_sha256 = format!("{:x}", self.wire_hash.clone().finalize());
        facts.sensor_sha256 = format!("{:x}", self.sensor_hash.clone().finalize());
        facts.pixel_content = if facts.sensor_bytes == 0 {
            "no-pixels"
        } else if facts.nonzero_bytes == 0 {
            "all-zero"
        } else if facts.nonzero_bytes == facts.a5_bytes {
            "zero-and-sentinel-pattern-only"
        } else {
            "nonzero-unvalidated"
        }
        .into();
        facts
    }

    pub fn sync(&mut self) -> Result<()> {
        for file in [&mut self.wire, &mut self.sensor, &mut self.metadata] {
            file.flush()?;
            file.sync_all()?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, Ordering};
    static NEXT: AtomicU64 = AtomicU64::new(1);
    fn make(expected: u64) -> (std::path::PathBuf, FrameWriter) {
        let p = std::env::temp_dir().join(format!(
            "raw-restart-frame-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        let w = FrameWriter::new(
            &p,
            expected,
            8,
            PayloadLayout::SequenceHeader {
                tag: 0x40,
                mask: 0xffffff,
                first: 1,
            },
        )
        .unwrap();
        (p, w)
    }
    #[test]
    fn wire_order_and_final_padding() {
        let (p, mut w) = make(6);
        assert!(!w.push(0, 0, 0, &[0x40, 0, 0, 1, 1, 2, 3, 4]).unwrap());
        assert!(w.push(1, 0, 0, &[0x40, 0, 0, 2, 5, 6, 9, 9]).unwrap());
        w.sync().unwrap();
        assert_eq!(
            fs::read(p.join("sensor.u16be.raw")).unwrap(),
            [1, 2, 3, 4, 5, 6]
        );
        assert!(w.facts().transport_complete);
        drop(w);
        fs::remove_dir_all(p).unwrap();
    }
    #[test]
    fn bad_sequence_is_preserved_without_becoming_pixels() {
        let (p, mut w) = make(8);
        assert!(w.push(0, 0, 0, &[0x40, 0, 0, 2, 1, 2, 3, 4]).is_err());
        w.sync().unwrap();
        assert_eq!(w.facts().sensor_bytes, 0);
        assert_eq!(fs::metadata(p.join("iso-payload.bin")).unwrap().len(), 8);
        drop(w);
        fs::remove_dir_all(p).unwrap();
    }
    #[test]
    fn all_zero_is_not_reported_as_valid_scene() {
        let (p, mut w) = make(4);
        assert!(w.push(0, 0, 0, &[0x40, 0, 0, 1, 0, 0, 0, 0]).unwrap());
        assert_eq!(w.facts().pixel_content, "all-zero");
        drop(w);
        fs::remove_dir_all(p).unwrap();
    }
    #[test]
    fn sentinel_pattern_is_not_scene_signal() {
        let (p, mut w) = make(4);
        w.push(0, 0, 0, &[0x40, 0, 0, 1, 0, 0xa5, 0, 0xa5]).unwrap();
        assert_eq!(w.facts().pixel_content, "zero-and-sentinel-pattern-only");
        drop(w);
        fs::remove_dir_all(p).unwrap();
    }
    #[test]
    fn dummy_packet_and_early_end_marker_follow_native_roles() {
        let (p, mut w) = make(8);
        assert!(!w.push(0, 0, 0, &[0x40, 0, 0, 0, 0, 0, 0, 0]).unwrap());
        assert!(!w.push(1, 0, 0, &[0x40, 0, 0, 1, 1, 2, 3, 4]).unwrap());
        assert!(w
            .push(2, 0, 0, &[0x40, 0xff, 0xff, 0xff, 0, 0, 0, 0])
            .is_err());
        assert_eq!(w.facts().sensor_bytes, 4);
        assert!(!w.facts().transport_complete);
        drop(w);
        fs::remove_dir_all(p).unwrap();
    }
}
