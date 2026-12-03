//! Opt-in type2/single-channel buffer-fill diagnostic. No camera operations.
//! All chunks are queued once before START, never requeued or wrapped. Each
//! completion exposes only a newly CPU-owned prefix; partial records remain in
//! the independent stream decoder. Full DMA snapshots require confirmed STOP.
use crate::{
    abi,
    event::{self, BusState},
    iso_stream::{McPacket, McStreamDecoder},
    transport::{self, CdevFd, Device, Epoch, Mapping, QueueProgress, ResourceAllocation},
};
use anyhow::{bail, ensure, Context, Result};
use serde::{Deserialize, Serialize};
use std::{fs::File, time::Duration};

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct McConfig {
    pub channel: u8,
    pub bandwidth: u32,
    pub chunk_count: usize,
    pub chunk_size: usize,
    pub max_payload: usize,
    pub tags: u32,
}
impl McConfig {
    pub fn capacity(&self) -> Result<usize> {
        self.chunk_count
            .checked_mul(self.chunk_size)
            .context("MC DMA capacity overflow")
    }
    pub fn validate(&self) -> Result<()> {
        ensure!(
            self.channel == 0,
            "this diagnostic only listens on channel0"
        );
        ensure!(
            (1..=4915).contains(&self.bandwidth),
            "invalid MC IRM bandwidth"
        );
        ensure!(
            self.tags == 15,
            "this diagnostic preserves the ordinary all-tag receive mask"
        );
        ensure!(
            self.max_payload == 4096,
            "this diagnostic is limited to H25 4096-byte wire payloads"
        );
        abi::mc_receive_control(self.chunk_size)?;
        ensure!(
            self.chunk_count > 0 && self.chunk_count <= u32::MAX as usize / 4,
            "invalid finite MC descriptor count"
        );
        // Diagnostic allocation bound, not a native camera protocol limit.
        ensure!(
            self.capacity()? <= 256 * 1024 * 1024,
            "MC diagnostic mapping exceeds 256MiB"
        );
        Ok(())
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct McReady {
    pub guid: u64,
    pub card: u32,
    pub generation: u32,
    pub channel: u8,
    pub channels_mask: u64,
    pub queued_chunks: usize,
    pub queued_bytes: usize,
    pub context_type: u32,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct McBatch {
    pub raw_event: Vec<u8>,
    pub completed_start: usize,
    pub completed_end: usize,
    /// Exactly the fresh completed range, even if it contains partial records.
    pub completed_bytes: Vec<u8>,
    pub packets: Vec<McPacket>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct McSnapshot {
    pub config: McConfig,
    pub context_type: u32,
    pub channels_mask: u64,
    pub queued_chunks: usize,
    pub completed_bytes: usize,
    pub parsed_bytes: usize,
    pub records: usize,
    pub partial_record: Vec<u8>,
    pub parser_error: Option<String>,
    pub invalid_reason: Option<String>,
    pub started: bool,
    pub stopped: bool,
    pub bytes: Vec<u8>,
    pub resource: ResourceAllocation,
    pub events: Vec<Vec<u8>>,
}

pub struct McReceiver {
    fd: Option<CdevFd>,
    irm_fd: Option<CdevFd>,
    mapping: Option<Mapping>,
    control_lease: Option<File>,
    epoch: Epoch,
    config: McConfig,
    pub resource: ResourceAllocation,
    handle: u32,
    descriptors: Vec<u32>,
    queued: usize,
    started: bool,
    stopped: bool,
    decoder: McStreamDecoder,
    pub events: Vec<Vec<u8>>,
}
impl McReceiver {
    pub fn config(&self) -> &McConfig {
        &self.config
    }
    pub fn completed_bytes(&self) -> usize {
        self.decoder.completed()
    }
    pub fn parsed_bytes(&self) -> usize {
        self.decoder.parsed()
    }
    pub fn exhausted(&self) -> bool {
        self.config
            .capacity()
            .is_ok_and(|capacity| self.decoder.completed() == capacity)
    }
    pub fn open(control: &Device, config: McConfig, timeout: Duration) -> Result<Self> {
        config.validate()?;
        control.check_generation()?;
        ensure!(
            control.path_speed()? >= 2,
            "MC diagnostic requires an S400-capable path"
        );
        let control_lease = control.fd.control_lease()?;
        let fd = transport::open_cdev(&control.path)?;
        control.epoch.register(&fd);
        transport::verify_new_fd(&fd, &control.path, &control.epoch)?;
        let irm_fd = transport::open_cdev(&control.path)?;
        control.epoch.register(&irm_fd);
        transport::verify_new_fd(&irm_fd, &control.path, &control.epoch)?;
        let mut create = abi::CreateIsoContext {
            context_type: 2,
            header_size: 0,
            channel: 0,
            speed: 0,
            closure: abi::MC_ISO_CLOSURE,
            handle: 0,
        };
        transport::ioctl(&fd, abi::CREATE_ISO_CONTEXT, &mut create)?;
        fd.set_iso_handle(create.handle);
        let mut channels = abi::SetIsoChannels {
            channels: 1,
            handle: create.handle,
        };
        // Never fall back to a broad/unoccupied channel mask after EBUSY.
        transport::ioctl(&fd, abi::SET_ISO_CHANNELS, &mut channels)?;
        ensure!(
            channels.channels == 1,
            "MC channel selection was broadened/changed"
        );
        let capacity = config.capacity()?;
        let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
        ensure!(page > 0, "cannot get MC page size");
        let page = page as usize;
        let mapped_len = capacity
            .checked_add(page - 1)
            .context("MC page alignment overflow")?
            / page
            * page;
        ensure!(
            mapped_len <= u32::MAX as usize,
            "MC completed u32 cannot address mapping"
        );
        let mapping = Mapping::new(&fd, mapped_len)?;
        let decoder = McStreamDecoder::new(capacity, config.max_payload)?;
        let descriptors = vec![abi::mc_receive_control(config.chunk_size)?; config.chunk_count];
        let resource = ResourceAllocation {
            mode: "fd_owned_kernel_auto_reallocate".into(),
            handle: 0,
            generation: control.epoch.expected.generation,
            requested_channels: 1,
            channel: -1,
            bandwidth: 0,
            allocation_event: Vec::new(),
            released: false,
            release_event: None,
        };
        let mut rx = Self {
            fd: Some(fd),
            irm_fd: Some(irm_fd),
            mapping: Some(mapping),
            control_lease: Some(control_lease),
            epoch: control.epoch.clone(),
            config,
            resource,
            handle: create.handle,
            descriptors,
            queued: 0,
            started: false,
            stopped: false,
            decoder,
            events: Vec::new(),
        };
        // Install the RAII owner before an asynchronous IRM request can exist.
        let irm = rx.irm_fd.as_ref().unwrap();
        let mut allocate = abi::IsoResource {
            closure: abi::IRM_CLOSURE,
            channels: 1,
            bandwidth: rx.config.bandwidth,
            handle: 0,
        };
        rx.epoch.check(irm)?;
        transport::ioctl(irm, abi::ALLOCATE_ISO_RESOURCE, &mut allocate)?;
        rx.resource.handle = allocate.handle;
        let raw = transport::read_event(irm, timeout)?;
        let ev = event::parse(&raw)?;
        rx.epoch.observe(&ev)?;
        let (channel, bandwidth) = transport::validate_resource(
            ev,
            abi::IRM_CLOSURE,
            abi::EVENT_ISO_RESOURCE_ALLOCATED,
            allocate.handle,
            0,
            rx.config.bandwidth,
        )?;
        rx.epoch.check(irm)?;
        rx.check_generation()?;
        control.check_generation()?;
        rx.resource.channel = channel;
        rx.resource.bandwidth = bandwidth;
        rx.resource.allocation_event = raw;
        Ok(rx)
    }
    pub fn check_generation(&self) -> Result<BusState> {
        self.epoch
            .check(self.fd.as_ref().context("MC receiver closed")?)
    }
    pub fn queue_all(&mut self) -> Result<QueueProgress> {
        ensure!(
            !self.started && !self.stopped,
            "MC finite queue only before START"
        );
        self.check_generation()?;
        if self.queued == self.config.chunk_count {
            return Ok(self.progress(0));
        }
        let packets = self.descriptors[self.queued..].as_ptr() as u64;
        let data = unsafe {
            self.mapping
                .as_ref()
                .unwrap()
                .ptr
                .as_ptr()
                .add(self.queued * self.config.chunk_size)
        } as u64;
        let size = ((self.config.chunk_count - self.queued) * 4) as u32;
        let mut queue = abi::QueueIso {
            packets,
            data,
            size,
            handle: self.handle,
        };
        let outcome = (|| -> Result<usize> {
            let count = transport::ioctl(self.fd.as_ref().unwrap(), abi::QUEUE_ISO, &mut queue)?;
            let accepted = transport::queue_accepted(
                packets,
                data,
                size,
                &queue,
                self.config.chunk_size,
                count as usize,
            )?;
            require_full_queue(accepted, self.config.chunk_count - self.queued)?;
            Ok(accepted)
        })();
        let accepted = match outcome {
            Ok(n) => n,
            Err(e) => {
                self.invalidate(format!("MC queue outcome unknown/invalid: {e:#}"));
                return Err(e);
            }
        };
        self.queued += accepted;
        self.check_generation()?;
        Ok(self.progress(accepted))
    }
    fn progress(&self, n: usize) -> QueueProgress {
        QueueProgress {
            accepted_this_call: n,
            queued_total: self.queued,
            remaining: self.config.chunk_count - self.queued,
            complete: self.queued == self.config.chunk_count,
        }
    }
    pub fn start(&mut self) -> Result<McReady> {
        ensure!(
            !self.started && !self.stopped,
            "MC receiver already started/stopped"
        );
        ensure!(
            self.queued == self.config.chunk_count,
            "MC partial queue cannot START"
        );
        self.check_generation()?;
        let mut start = abi::StartIso {
            cycle: -1,
            sync: 0,
            tags: self.config.tags,
            handle: self.handle,
        };
        if let Err(e) = transport::ioctl(self.fd.as_ref().unwrap(), abi::START_ISO, &mut start) {
            self.invalidate(format!("MC START outcome failed: {e:#}"));
            return Err(e);
        }
        self.fd.as_ref().unwrap().mark_started();
        self.started = true;
        self.check_generation()?;
        Ok(McReady {
            guid: self.epoch.guid,
            card: self.epoch.card,
            generation: self.epoch.expected.generation,
            channel: 0,
            channels_mask: 1,
            queued_chunks: self.queued,
            queued_bytes: self.config.capacity()?,
            context_type: 2,
        })
    }
    fn invalidate(&mut self, reason: String) {
        self.decoder.invalidate(reason.clone());
        self.epoch.invalidate(reason);
    }
    pub fn poll_batch(&mut self, timeout: Duration) -> Result<Option<McBatch>> {
        ensure!(self.started, "MC receiver has not started");
        if let Err(e) = self.check_generation() {
            self.decoder
                .invalidate(format!("generation invalid: {e:#}"));
            return Err(e);
        }
        let raw = match transport::poll_event(self.fd.as_ref().unwrap(), timeout) {
            Ok(Some(raw)) => raw,
            Ok(None) => {
                self.check_generation()?;
                return Ok(None);
            }
            Err(e) => {
                self.invalidate(format!("MC event read: {e:#}"));
                return Err(e);
            }
        };
        self.events.push(raw.clone());
        let outcome = (|| -> Result<McBatch> {
            let end = observe_completed(
                &self.epoch,
                &raw,
                self.config.capacity()?,
                self.decoder.completed(),
            )?;
            let start = self.decoder.completed();
            self.check_generation()?;
            let bytes = self.mapping.as_ref().unwrap().copy(start, end - start)?;
            let packets = self.decoder.push_completed(start, &bytes)?;
            // A reset during the copy/parse discards this batch; never deliver
            // potentially mixed-epoch bytes to the caller's frame writer.
            self.check_generation()?;
            Ok(McBatch {
                raw_event: raw,
                completed_start: start,
                completed_end: end,
                completed_bytes: bytes,
                packets,
            })
        })();
        match outcome {
            Ok(batch) => Ok(Some(batch)),
            Err(e) => {
                self.invalidate(format!("MC completion validation: {e:#}"));
                Err(e)
            }
        }
    }
    /// FLUSH may advance completed partway into a chunk/record. Drain poll_batch
    /// afterwards; this never grants ownership of bytes beyond that offset.
    pub fn flush(&mut self) -> Result<()> {
        ensure!(self.started, "MC has not started");
        self.check_generation()?;
        let mut arg = abi::Handle {
            handle: self.handle,
        };
        transport::ioctl(
            self.fd.as_ref().context("MC receiver closed")?,
            abi::FLUSH_ISO,
            &mut arg,
        )?;
        self.check_generation()?;
        Ok(())
    }
    pub fn stop(&mut self) -> Result<()> {
        if self.stopped {
            return Ok(());
        }
        self.fd.as_ref().context("MC receiver closed")?.stop_iso()?;
        self.stopped = true;
        Ok(())
    }
    pub fn snapshot(&self) -> Result<McSnapshot> {
        self.fd
            .as_ref()
            .context("MC receiver closed before snapshot")?
            .ensure_stop_confirmed()?;
        ensure!(self.stopped, "MC full snapshot requires confirmed STOP");
        let mapping = self
            .mapping
            .as_ref()
            .context("MC mapping already unmapped")?;
        Ok(McSnapshot {
            config: self.config.clone(),
            context_type: 2,
            channels_mask: 1,
            queued_chunks: self.queued,
            completed_bytes: self.decoder.completed(),
            parsed_bytes: self.decoder.parsed(),
            records: self.decoder.records(),
            partial_record: self.decoder.pending().to_vec(),
            parser_error: self.decoder.fault().map(str::to_owned),
            invalid_reason: self.epoch.invalid_reason(),
            started: self.started,
            stopped: self.stopped,
            bytes: mapping.copy(0, mapping.len)?,
            resource: self.resource.clone(),
            events: self.events.clone(),
        })
    }
    pub fn release_resources(&mut self, timeout: Duration) -> Result<()> {
        ensure!(self.stopped, "STOP MC before IRM release");
        self.fd
            .as_ref()
            .context("MC receiver closed")?
            .ensure_stop_confirmed()?;
        if self.resource.released {
            return Ok(());
        }
        let fd = self.irm_fd.as_ref().context("MC IRM fd closed")?;
        self.epoch.check(fd)?;
        let mut release = abi::Handle {
            handle: self.resource.handle,
        };
        transport::ioctl(fd, abi::DEALLOCATE_ISO_RESOURCE, &mut release)?;
        let raw = transport::read_event(fd, timeout)?;
        self.resource.release_event = Some(raw.clone());
        let ev = event::parse(&raw)?;
        self.epoch.observe(&ev)?;
        transport::validate_resource(
            ev,
            abi::IRM_CLOSURE,
            abi::EVENT_ISO_RESOURCE_DEALLOCATED,
            self.resource.handle,
            0,
            self.config.bandwidth,
        )?;
        self.epoch.check(fd)?;
        self.resource.released = true;
        Ok(())
    }
    /// STOP -> close RX -> close IRM -> unmap -> release control flock lease.
    /// Even failed STOP cannot permit another session to overlap a retained VMA.
    pub fn finish(mut self) -> Result<()> {
        let result = self.stop();
        self.fd.take();
        self.irm_fd.take();
        self.mapping.take();
        self.control_lease.take();
        result
    }
}
impl Drop for McReceiver {
    fn drop(&mut self) {
        let _ = self.stop();
        drop(self.fd.take());
        drop(self.irm_fd.take());
        drop(self.mapping.take());
        drop(self.control_lease.take());
    }
}

/// This is a byte-wise native-endian cdev event, NOT a PPB flexible header list.
/// fw_iso_buffer_lookup allows final==capacity; zero is never treated as wrap.
fn completed_offset(raw: &[u8], capacity: usize, previous: usize) -> Result<usize> {
    ensure!(raw.len() == 16, "MC interrupt must contain exactly16 bytes");
    ensure!(
        u64::from_ne_bytes(raw[..8].try_into().unwrap()) == abi::MC_ISO_CLOSURE,
        "MC completion closure mismatch"
    );
    ensure!(
        u32::from_ne_bytes(raw[8..12].try_into().unwrap()) == abi::EVENT_ISO_INTERRUPT_MULTICHANNEL,
        "unexpected MC completion event type"
    );
    let end = u32::from_ne_bytes(raw[12..].try_into().unwrap()) as usize;
    ensure!(
        end >= previous && end <= capacity,
        "MC completion regressed/wrapped or exceeded finite capacity"
    );
    Ok(end)
}

fn observe_completed(epoch: &Epoch, raw: &[u8], capacity: usize, previous: usize) -> Result<usize> {
    // A BUS_RESET is decoded/observed before any mapped byte is read.
    if raw.len() >= 12 && u32::from_ne_bytes(raw[8..12].try_into().unwrap()) == abi::EVENT_BUS_RESET
    {
        epoch.observe(&event::parse(raw)?)?;
        bail!("MC bus reset");
    }
    completed_offset(raw, capacity, previous)
}

fn require_full_queue(accepted: usize, requested: usize) -> Result<()> {
    // queue_iso_buffer_fill appends per-page descriptors before returning. If
    // allocation fails partway through a chunk, core's accepted count excludes
    // that chunk but an incomplete descriptor prefix may already be appended.
    // No safe suffix retry/rollback is established: STOP and close the context.
    ensure!(accepted == requested,
        "MC short queue ({accepted}/{requested}); possible partial descriptor chunk, retry forbidden");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    fn event_bytes(end: u32) -> Vec<u8> {
        let mut v = abi::MC_ISO_CLOSURE.to_ne_bytes().to_vec();
        v.extend_from_slice(&abi::EVENT_ISO_INTERRUPT_MULTICHANNEL.to_ne_bytes());
        v.extend_from_slice(&end.to_ne_bytes());
        v
    }
    #[test]
    fn completed_is_linear_offset_with_partial_duplicate_and_final_endpoint() {
        assert_eq!(
            completed_offset(&event_bytes(4104), 8208, 4096).unwrap(),
            4104
        );
        assert_eq!(
            completed_offset(&event_bytes(4104), 8208, 4104).unwrap(),
            4104
        );
        assert_eq!(
            completed_offset(&event_bytes(8208), 8208, 4104).unwrap(),
            8208
        );
        assert!(completed_offset(&event_bytes(0), 8208, 4104).is_err());
        assert!(completed_offset(&event_bytes(8209), 8208, 4104).is_err());
        assert!(completed_offset(&event_bytes(4104)[..15], 8208, 0).is_err());
        let mut bad = event_bytes(4104);
        bad[0] ^= 1;
        assert!(completed_offset(&bad, 8208, 0).is_err());
        let mut bad = event_bytes(4104);
        bad[8] = abi::EVENT_ISO_INTERRUPT as u8;
        assert!(completed_offset(&bad, 8208, 0).is_err());
    }
    #[test]
    fn reset_event_invalidates_shared_epoch_before_any_dma_range_is_returned() {
        let state = BusState {
            node_id: 0xffc1,
            local_node_id: 0xffc0,
            bm_node_id: 0xffc0,
            irm_node_id: 0xffc0,
            root_node_id: 0xffc0,
            generation: 4,
        };
        let epoch = Epoch::new(state, 0, 17);
        let mut raw = abi::RESET_CLOSURE.to_ne_bytes().to_vec();
        raw.extend_from_slice(&abi::EVENT_BUS_RESET.to_ne_bytes());
        for v in [0xffc1u32, 0xffc0, 0xffc0, 0xffc0, 0xffc0, 5] {
            raw.extend_from_slice(&v.to_ne_bytes());
        }
        assert!(observe_completed(&epoch, &raw, 8192, 0).is_err());
        assert!(epoch.invalid_reason().unwrap().contains("bus reset"));
        assert!(epoch
            .observe(&event::Event::Unknown {
                closure: 0,
                event_type: 9
            })
            .is_err());
    }
    #[test]
    fn descriptor_capacity_includes_record_envelope_and_is_finite() {
        let good = McConfig {
            channel: 0,
            bandwidth: 4915,
            chunk_count: 11089 + 256,
            chunk_size: 4104,
            max_payload: 4096,
            tags: 15,
        };
        good.validate().unwrap();
        assert_eq!(good.capacity().unwrap(), (11089 + 256) * 4104);
        let mut bad = good.clone();
        bad.channel = 1;
        assert!(bad.validate().is_err());
        let mut bad = good.clone();
        bad.chunk_size = 65536;
        assert!(bad.validate().is_err());
        let mut bad = good.clone();
        bad.chunk_count = usize::MAX;
        assert!(bad.validate().is_err());
        let mut bad = good.clone();
        bad.chunk_size = 65532;
        assert!(bad.validate().is_err());
        let mut bad = good;
        bad.max_payload = 8192;
        assert!(bad.validate().is_err());
        require_full_queue(3, 3).unwrap();
        assert!(require_full_queue(2, 3).is_err());
        assert!(require_full_queue(0, 3).is_err());
    }
}
