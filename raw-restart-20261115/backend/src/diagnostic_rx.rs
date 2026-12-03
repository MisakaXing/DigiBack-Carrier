//! Binary-only selection of two receive modes. Camera policy is unchanged.
use anyhow::{ensure, Result};
use phaseone_raw_backend::{
    mc_receiver::{McConfig, McReceiver},
    Device, IsoConfig, IsoReceiver, QueueProgress,
};
use serde_json::{json, Value};
use std::time::Duration;

pub enum Receiver {
    Packet(IsoReceiver),
    BufferFill(McReceiver),
}
pub struct Packet {
    pub index: usize,
    pub header_word: u32,
    pub timestamp: u32,
    pub payload: Vec<u8>,
    pub event_payload: Vec<u8>,
    pub issues: Vec<String>,
}
pub struct Batch {
    pub evidence: Value,
    pub packets: Vec<Packet>,
}
pub struct Snapshot {
    pub bytes: Vec<u8>,
    pub metadata: Value,
    pub summary: Value,
}
impl Receiver {
    pub fn open(
        device: &Device,
        mode: &str,
        config: IsoConfig,
        header_size: u32,
        timeout: Duration,
    ) -> Result<Self> {
        if mode == "buffer-fill" {
            ensure!(header_size == 8, "PPB header selection is not valid for buffer-fill");
            ensure!(config.slot_size == 4096, "buffer-fill trial requires H25 4096-byte packets");
            Ok(Self::BufferFill(McReceiver::open(device, McConfig {
                channel: config.channel,
                bandwidth: config.bandwidth,
                chunk_count: config.slot_count,
                chunk_size: config.slot_size + 8,
                max_payload: config.slot_size,
                tags: config.tags,
            }, timeout)?))
        } else {
            ensure!(mode == "ppb", "unknown receive mode");
            Ok(Self::Packet(IsoReceiver::open_with_header_size(device, config, timeout, header_size)?))
        }
    }
    pub fn queue_all(&mut self) -> Result<QueueProgress> {
        match self { Self::Packet(rx) => rx.queue_all(), Self::BufferFill(rx) => rx.queue_all() }
    }
    pub fn start(&mut self) -> Result<(u8, Value)> {
        match self {
            Self::Packet(rx) => { let ready = rx.start()?; Ok((ready.channel, json!(ready))) }
            Self::BufferFill(rx) => { let ready = rx.start()?; Ok((ready.channel, json!(ready))) }
        }
    }
    pub fn poll_batch(&mut self, timeout: Duration) -> Result<Option<Batch>> {
        match self {
            Self::Packet(rx) => Ok(rx.poll_batch(timeout)?.map(|b| Batch {
                evidence: json!({"cycle":b.cycle,"event":b.raw_event,"rx_mode":"ppb"}),
                packets: b.packets.into_iter().map(|p| {
                    let mut issues = p.issues;
                    if p.truncated { issues.push("truncated".into()); }
                    Packet { index:p.slot,header_word:u32::from_be_bytes(p.header.bytes[..4].try_into().unwrap()),
                        timestamp:p.header.timestamp_raw,payload:p.payload,event_payload:p.event_payload,issues }
                }).collect(),
            })),
            Self::BufferFill(rx) => {
                let batch = match rx.poll_batch(timeout)? {
                    Some(b) => Some(b),
                    None => { rx.flush()?; rx.poll_batch(Duration::ZERO)? }
                };
                Ok(batch.map(|b| {
                    let evidence = json!({"rx_mode":"buffer-fill","event":b.raw_event,
                        "completed_start":b.completed_start,"completed_end":b.completed_end,
                        "records":b.packets.iter().map(|p| json!({"index":p.index,"stream_offset":p.offset,
                            "record_bytes":p.record_bytes.len(),"header_word":p.header_word,
                            "trailer_word":p.trailer_word,"event_code":p.event_code,"speed":p.speed})).collect::<Vec<_>>()});
                    Batch { evidence, packets:b.packets.into_iter().map(|p| Packet {
                        index:p.index,header_word:p.header_word,timestamp:p.trailer_word,payload:p.payload,
                        event_payload:Vec::new(),issues:Vec::new(),
                    }).collect() }
                }))
            }
        }
    }
    pub fn stop(&mut self) -> Result<()> {
        match self { Self::Packet(rx) => rx.stop(), Self::BufferFill(rx) => rx.stop() }
    }
    pub fn snapshot(&mut self) -> Result<Snapshot> {
        match self {
            Self::Packet(rx) => {
                let mut s = rx.snapshot()?;
                let bytes = std::mem::take(&mut s.bytes);
                let summary = json!({"rx_mode":"ppb","dma_bytes":bytes.len(),"completed_slots":s.completed_total,
                    "pending_slots":s.pending_slots.len(),"epoch_invalid":s.invalid_reason,"header_size":s.header_size});
                Ok(Snapshot { bytes, metadata:json!(s), summary })
            }
            Self::BufferFill(rx) => {
                let mut s = rx.snapshot()?;
                let bytes = std::mem::take(&mut s.bytes);
                let summary = json!({"rx_mode":"buffer-fill","dma_bytes":bytes.len(),"completed_dma_bytes":s.completed_bytes,
                    "decoded_records":s.records,"parsed_bytes":s.parsed_bytes,"partial_record_bytes":s.partial_record.len(),
                    "epoch_invalid":s.invalid_reason,"parser_error":s.parser_error,"channels_mask":s.channels_mask});
                Ok(Snapshot { bytes, metadata:json!(s), summary })
            }
        }
    }
    pub fn release_resources(&mut self, timeout: Duration) -> Result<()> {
        match self { Self::Packet(rx) => rx.release_resources(timeout), Self::BufferFill(rx) => rx.release_resources(timeout) }
    }
    pub fn finish(self) -> Result<()> {
        match self { Self::Packet(rx) => rx.finish(), Self::BufferFill(rx) => rx.finish() }
    }
}
