//! Native command 0x2803 download: actual Windows wire prefix + Core block tail.
//! This reads factory bytes; it never writes them to camera nonvolatile memory.
use crate::{camera::Camera, AsyncRegion, AsyncRegionConfig, AsyncWrite};
use anyhow::{ensure, Context, Result};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::{
    fs::{self, File, OpenOptions},
    io::Write,
    path::Path,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};

pub const HOST_REGION: u64 = 0xffff_f0df_0000;
pub const HOST_CAPACITY: u32 = 0xfffc;
pub const LOGICAL_BLOCK: usize = 0xfc00;
const MAX_FACTORY_BYTES: usize = 32 * 1024 * 1024;

pub fn command_words(
    local_node: u32,
    host_address: u64,
    index: u16,
    blocks: u16,
    logical: usize,
) -> Result<[u32; 6]> {
    ensure!(
        local_node <= 0xffff && local_node & 63 != 63,
        "invalid unicast local node"
    );
    ensure!(
        host_address < 1u64 << 48 && host_address % 4 == 0,
        "invalid local return address"
    );
    ensure!(index > 0 && index <= blocks, "invalid native block index");
    ensure!(
        logical > 0 && logical <= LOGICAL_BLOCK,
        "invalid native block size"
    );
    Ok([
        (local_node << 16) | ((host_address >> 32) as u32),
        host_address as u32,
        0x0170fffc,
        0x28030000 | u32::from(index),
        (u32::from(blocks) << 16) | logical as u32,
        0,
    ])
}

/// Coverage counts bytes at their real address, not notification totals.
pub struct Coverage {
    pub bytes: Vec<u8>,
    seen: Vec<bool>,
    pub filled: usize,
    pub repeated: usize,
}
impl Coverage {
    pub fn new(size: usize) -> Self {
        Self {
            bytes: vec![0xa5; size],
            seen: vec![false; size],
            filled: 0,
            repeated: 0,
        }
    }
    pub fn insert(&mut self, offset: usize, data: &[u8]) -> Result<()> {
        let end = offset
            .checked_add(data.len())
            .context("coverage offset overflow")?;
        ensure!(
            !data.is_empty() && end <= self.bytes.len(),
            "camera write exceeds logical block"
        );
        for (i, &byte) in data.iter().enumerate() {
            let at = offset + i;
            if self.seen[at] {
                ensure!(self.bytes[at] == byte, "conflicting repeated byte at {at}");
                self.repeated += 1;
            } else {
                self.bytes[at] = byte;
                self.seen[at] = true;
                self.filled += 1;
            }
        }
        Ok(())
    }
    pub fn complete(&self) -> bool {
        self.filled == self.bytes.len()
    }
}

fn save(path: &Path, value: &impl serde::Serialize) -> Result<()> {
    let mut f = OpenOptions::new().write(true).create_new(true).open(path)?;
    // Byte-array evidence is large: avoid one write syscall per JSON token.
    f.write_all(&serde_json::to_vec_pretty(value)?)?;
    writeln!(f)?;
    f.sync_all()?;
    Ok(())
}
fn accept_write(
    coverage: &mut Coverage,
    write: AsyncWrite,
    base: u64,
    events: &mut File,
) -> Result<()> {
    events.write_all(&(write.raw_event.len() as u32).to_le_bytes())?;
    events.write_all(&write.raw_event)?;
    let relative = write
        .request
        .offset
        .checked_sub(base)
        .context("write below region")? as usize;
    coverage.insert(relative, &write.request.data)
}

pub fn download(camera: &mut Camera, out: &Path, cancelled: &AtomicBool) -> Result<Value> {
    ensure!(
        camera.read(0xf8380008)? == 0,
        "calibration download requires disabled image transfer"
    );
    let size = camera.read(0xf83a0064)? as usize;
    ensure!(
        size > 0 && size <= MAX_FACTORY_BYTES,
        "factory calibration size {size} exceeds diagnostic bound"
    );
    let checksum = camera.read(0x783a0068)?;
    let identity = if camera.facts.primary_capabilities & 2 != 0 {
        Some(camera.read(0xf83a0070)?)
    } else {
        None
    };
    let counter_before = camera.read(0xf83a0060)?;
    let block_count = size.div_ceil(LOGICAL_BLOCK);
    ensure!(
        block_count <= u16::MAX as usize,
        "native block count exceeds field"
    );
    let dla = *camera
        .facts
        .csr_bases
        .get(&0x7c)
        .context("ROM has no DLA CSR group")?;
    ensure!(
        camera.device.path_speed()? >= 1,
        "Windows calibration prefix requires at least S200 path"
    );
    let folder = out.join("blocks");
    fs::create_dir(&folder)?;
    let partial = out.join("calibration.partial.bin");
    let mut blob = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&partial)?;
    let mut completed = 0usize;
    let mut reports = Vec::new();
    let start = Instant::now();
    let result = (|| -> Result<()> {
        for number in 1..=block_count {
            ensure!(
                !cancelled.load(Ordering::Relaxed),
                "calibration download cancelled"
            );
            ensure!(
                start.elapsed() < Duration::from_secs(120),
                "calibration total deadline expired"
            );
            let logical = (size - completed).min(LOGICAL_BLOCK);
            let block_dir = folder.join(format!("block-{number:05}"));
            fs::create_dir(&block_dir)?;
            let mut receiver = AsyncRegion::open(
                &camera.device,
                AsyncRegionConfig {
                    offset: HOST_REGION,
                    length: HOST_CAPACITY,
                    max_request_bytes: HOST_CAPACITY,
                },
                Duration::from_secs(20),
            )?;
            save(&block_dir.join("region.json"), &receiver.info)?;
            let words = command_words(
                receiver.info.destination_node_id,
                receiver.info.offset,
                number as u16,
                block_count as u16,
                logical,
            )?;
            let wire: Vec<u8> = words.iter().flat_map(|q| q.to_be_bytes()).collect();
            let mut coverage = Coverage::new(logical);
            let mut raw_events = OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(block_dir.join("requests.bin"))?;
            let transaction = (|| -> Result<()> {
                camera.journal.record("calibration_block_command",json!({"block":number,"blocks":block_count,
                    "logical_bytes":logical,"host_region":receiver.info,"dla_address":format!("0x{dla:012x}"),"wire_quadlets":words}))?;
                // The prefix and tail are already in bus byte order. There is
                // no retry after unknown write/ACK outcome.
                camera
                    .device
                    .write_block(dla, &wire, wire.len(), Duration::from_secs(3))?;
                while !coverage.complete() {
                    ensure!(
                        !cancelled.load(Ordering::Relaxed),
                        "calibration download cancelled"
                    );
                    if let Some(write) = receiver.poll_write(Duration::from_millis(200))? {
                        // REQUEST2 length excludes link padding. Cover logical
                        // N bytes, not Core's rounded buffer allocation size.
                        accept_write(&mut coverage, write, receiver.info.offset, &mut raw_events)?;
                    }
                }
                let deadline = Instant::now() + Duration::from_secs(5);
                loop {
                    let state = camera.read(0x783c0018)?;
                    ensure!(
                        state <= 1,
                        "camera calibration command error: {:#x}",
                        0x012e0000 | state
                    );
                    if state == 0 {
                        break;
                    }
                    ensure!(
                        Instant::now() < deadline,
                        "camera calibration busy deadline expired"
                    );
                    ensure!(
                        !cancelled.load(Ordering::Relaxed),
                        "calibration download cancelled"
                    );
                    // Windows bus backing memory replies to late operations
                    // automatically. Keep serving this Linux endpoint while
                    // matching Core's 100ms command-status poll boundary.
                    if let Some(write) = receiver.poll_write(Duration::from_millis(100))? {
                        accept_write(&mut coverage, write, receiver.info.offset, &mut raw_events)?;
                    }
                }
                Ok(())
            })();
            // Retain every received byte/event even when the command failed.
            raw_events.flush()?;
            raw_events.sync_all()?;
            fs::write(block_dir.join("body.bin"), &coverage.bytes)?;
            let cleanup = receiver.deallocate();
            save(&block_dir.join("request-records.json"), &receiver.records)?;
            save(&block_dir.join("events.json"), &receiver.events)?;
            let block_report = json!({"index":number,"logical_bytes":logical,"covered_bytes":coverage.filled,
                "repeated_bytes":coverage.repeated,"coverage_complete":coverage.complete(),
                "command_words":words,"transaction_error":transaction.as_ref().err().map(|e|format!("{e:#}")),
                "cleanup_ok":cleanup.is_ok(),"cleanup_error":cleanup.as_ref().err().map(|e|format!("{e:#}")),
                "body_sha256":format!("{:x}",Sha256::digest(&coverage.bytes))});
            save(&block_dir.join("result.json"), &block_report)?;
            reports.push(block_report);
            receiver.close()?;
            transaction?;
            cleanup?;
            blob.write_all(&coverage.bytes)?;
            blob.flush()?;
            blob.sync_all()?;
            completed += logical;
            camera.journal.record(
                "calibration_block_complete",
                json!({"block":number,"blocks":block_count,"completed_bytes":completed}),
            )?;
        }
        Ok(())
    })();
    blob.flush()?;
    blob.sync_all()?;
    drop(blob);
    let counter_after = camera.read(0xf83a0060).ok();
    let bytes = fs::read(&partial)?;
    let nonzero = bytes.iter().filter(|&&v| v != 0).count();
    let complete = result.is_ok() && completed == size;
    if complete {
        fs::rename(&partial, out.join("calibration.bin"))?;
    }
    Ok(
        json!({"mode":"calibration","camera":camera.facts,"requested_bytes":size,"completed_bytes":completed,
        "blocks":reports,"calibration_download_complete":complete,"download_error":result.err().map(|e|format!("{e:#}")),
        "nonzero_bytes":nonzero,"payload_sha256":format!("{:x}",Sha256::digest(&bytes)),
        "reported_checksum16":checksum,"checksum_verified":false,"calibration_identity_field":identity,
        "counter_before":counter_before,"counter_after":counter_after,"image_transfer_armed":false,"factory_data_written":false,
        "duration_ms":start.elapsed().as_millis()}),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_driver_wire_example() {
        let q = command_words(0xffc0, HOST_REGION, 1, 2, 12).unwrap();
        assert_eq!(
            q,
            [0xffc0ffff, 0xf0df0000, 0x0170fffc, 0x28030001, 0x0002000c, 0]
        );
        assert_eq!(
            q.iter().flat_map(|v| v.to_be_bytes()).collect::<Vec<_>>(),
            [
                0xff, 0xc0, 0xff, 0xff, 0xf0, 0xdf, 0, 0, 1, 0x70, 0xff, 0xfc, 0x28, 3, 0, 1, 0, 2,
                0, 12, 0, 0, 0, 0
            ]
        );
    }
    #[test]
    fn logical_tail_not_rounded_capacity() {
        assert_eq!(
            command_words(0xffc1, HOST_REGION, 2, 2, 5).unwrap()[4],
            0x00020005
        );
        let mut c = Coverage::new(5);
        c.insert(4, &[5]).unwrap();
        c.insert(0, &[1, 2, 3, 4]).unwrap();
        assert!(c.complete());
        assert_eq!(c.bytes, [1, 2, 3, 4, 5]);
    }
    #[test]
    fn duplicate_bytes_do_not_hide_a_hole() {
        let mut c = Coverage::new(8);
        c.insert(0, &[1, 2, 3, 4]).unwrap();
        c.insert(0, &[1, 2, 3, 4]).unwrap();
        assert_eq!(c.filled, 4);
        assert!(!c.complete());
        assert_eq!(c.repeated, 4);
        assert!(c.insert(3, &[9]).is_err());
        assert!(c.insert(7, &[0, 0]).is_err());
    }
    #[test]
    fn malformed_native_fields_rejected() {
        assert!(command_words(0xffff, HOST_REGION, 1, 1, 4).is_err());
        assert!(command_words(0xffc0, HOST_REGION, 0, 1, 4).is_err());
        assert!(command_words(0xffc0, HOST_REGION, 2, 1, 4).is_err());
        assert!(command_words(0xffc0, HOST_REGION, 1, 1, 0xfc01).is_err());
    }
}
