//! Direct libc Linux cdev transport. All acquisition policy belongs to the caller.
//!
//! A closed descriptor does not prove that receive DMA stopped: its VMA can
//! retain the kernel file/context. Only a successful STOP ioctl permits a stable
//! full-buffer snapshot. Cleanup still closes fds and unmaps on STOP failure.
//! Each receiver retains a duplicate of the control open-file description, so
//! its flock survives dropping Device and is released only after RX unmapping.
use crate::{
    abi,
    event::{self, BusState, Event, IsoHeader},
    rom::Rom,
};
use anyhow::{bail, ensure, Context, Result};
use serde::{Deserialize, Serialize};
use std::{
    collections::VecDeque,
    fs::{File, OpenOptions},
    io,
    marker::PhantomData,
    os::{
        fd::{AsRawFd, FromRawFd, IntoRawFd},
        unix::fs::OpenOptionsExt,
    },
    path::{Path, PathBuf},
    ptr::NonNull,
    rc::Rc,
    sync::{
        atomic::{AtomicI32, Ordering},
        Arc, Mutex, Weak,
    },
    time::{Duration, Instant},
};

// All cdev handles are confined to their creating thread. Closing one epoch
// cannot race a syscall in another thread or accidentally reuse its fd number.
pub(crate) struct CdevFd {
    inner: Arc<FdInner>,
    _single_thread: PhantomData<Rc<()>>,
}
struct FdInner {
    raw: AtomicI32,
    iso_handle: Mutex<Option<u32>>,
    stop_status: Mutex<StopStatus>,
}
#[derive(Clone, Default)]
struct StopStatus {
    confirmed: bool,
    last_error: Option<String>,
}
impl CdevFd {
    pub(crate) fn from_file(file: File) -> Self {
        Self {
            inner: Arc::new(FdInner {
                raw: AtomicI32::new(file.into_raw_fd()),
                iso_handle: Mutex::new(None),
                stop_status: Mutex::new(StopStatus::default()),
            }),
            _single_thread: PhantomData,
        }
    }
    pub(crate) fn set_iso_handle(&self, handle: u32) {
        *self
            .inner
            .iso_handle
            .lock()
            .unwrap_or_else(|e| e.into_inner()) = Some(handle)
    }
    // Shared lifecycle primitives for the independent type2 receiver. These
    // preserve the same epoch invalidation/STOP confirmation as ordinary PPB.
    pub(crate) fn stop_iso(&self) -> Result<()> {
        self.inner.stop_iso()
    }
    pub(crate) fn ensure_stop_confirmed(&self) -> Result<()> {
        self.inner.ensure_stop_confirmed()
    }
    pub(crate) fn mark_started(&self) {
        self.inner.mark_started()
    }
    pub(crate) fn control_lease(&self) -> Result<File> {
        ensure!(
            self.as_raw_fd() >= 0,
            "control fd closed before receiver lease"
        );
        // dup keeps the SAME open-file description and flock; it does not open
        // another cdev client. It has no transport operations of its own.
        let raw = unsafe { libc::fcntl(self.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 0) };
        if raw < 0 {
            return Err(io::Error::last_os_error()).context("duplicate control lock lease");
        }
        Ok(unsafe { File::from_raw_fd(raw) })
    }
}
impl AsRawFd for CdevFd {
    fn as_raw_fd(&self) -> i32 {
        self.inner.raw.load(Ordering::SeqCst)
    }
}
impl FdInner {
    fn stop_iso(&self) -> Result<()> {
        let Some(handle) = *self.iso_handle.lock().unwrap_or_else(|e| e.into_inner()) else {
            return Ok(());
        };
        let mut status = self.stop_status.lock().unwrap_or_else(|e| e.into_inner());
        if status.confirmed {
            return Ok(());
        }
        let raw = self.raw.load(Ordering::SeqCst);
        if raw < 0 {
            let reason = status
                .last_error
                .get_or_insert_with(|| "fd closed without a confirmed STOP ioctl".into());
            bail!("receive DMA stop is unconfirmed: {reason}")
        }
        let mut arg = abi::Handle { handle };
        let result = unsafe { libc::ioctl(raw, abi::STOP_ISO as _, &mut arg) };
        if result < 0 {
            let reason = format!("STOP_ISO failed: {}", io::Error::last_os_error());
            status.last_error = Some(reason.clone());
            bail!("{reason}")
        }
        status.confirmed = true;
        status.last_error = None;
        Ok(())
    }
    fn ensure_stop_confirmed(&self) -> Result<()> {
        let status = self.stop_status.lock().unwrap_or_else(|e| e.into_inner());
        ensure!(
            status.confirmed,
            "receive DMA stop is unconfirmed; snapshot refused: {}",
            status
                .last_error
                .as_deref()
                .unwrap_or("no successful STOP ioctl")
        );
        Ok(())
    }
    fn mark_started(&self) {
        *self.stop_status.lock().unwrap_or_else(|e| e.into_inner()) = StopStatus::default();
    }
    fn close(&self) {
        // Failure remains recorded after close; the VMA may still own a live
        // kernel context until Mapping::drop finally unmaps it.
        let _ = self.stop_iso();
        let raw = self.raw.swap(-1, Ordering::SeqCst);
        if raw < 0 {
            return;
        }
        unsafe {
            libc::close(raw);
        }
    }
}
impl Drop for FdInner {
    fn drop(&mut self) {
        self.close()
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DeviceInfo {
    pub path: String,
    pub abi_version: u32,
    pub card: u32,
    pub bus: BusState,
    pub rom: Rom,
}
#[derive(Clone)]
pub(crate) struct Epoch {
    pub(crate) expected: BusState,
    pub(crate) card: u32,
    pub(crate) guid: u64,
    invalid: Arc<Mutex<Option<String>>>,
    fds: Arc<Mutex<Vec<Weak<FdInner>>>>,
}
impl Epoch {
    pub(crate) fn invalid_reason(&self) -> Option<String> {
        self.invalid.lock().unwrap_or_else(|e| e.into_inner()).clone()
    }
    pub(crate) fn new(expected: BusState, card: u32, guid: u64) -> Self {
        Self {
            expected,
            card,
            guid,
            invalid: Arc::new(Mutex::new(None)),
            fds: Arc::new(Mutex::new(Vec::new())),
        }
    }
    pub(crate) fn register(&self, fd: &CdevFd) {
        self.fds
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .push(Arc::downgrade(&fd.inner))
    }
    pub(crate) fn invalidate(&self, reason: impl Into<String>) {
        let mut slot = self.invalid.lock().unwrap_or_else(|e| e.into_inner());
        if slot.is_none() {
            *slot = Some(reason.into())
        }
        // Attempt STOP on every RX, record each result, then close fds. A final
        // snapshot is permitted only if its context has confirmed STOP.
        let fds: Vec<_> = self
            .fds
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .iter()
            .filter_map(Weak::upgrade)
            .collect();
        for fd in &fds {
            let _ = fd.stop_iso();
        }
        // The receiver's duplicate control lease retains flock until unmapping,
        // including if these STOP attempts failed and the VMA retains its file.
        for fd in fds.iter().rev() {
            fd.close();
        }
    }
    fn ensure_valid(&self) -> Result<()> {
        if let Some(reason) = self
            .invalid
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .as_ref()
        {
            bail!("capture epoch invalid: {reason}")
        }
        Ok(())
    }
    fn compare(&self, card: u32, state: &BusState) -> Result<()> {
        self.ensure_valid()?;
        if card != self.card
            || state.generation != self.expected.generation
            || state.node_id != self.expected.node_id
            || state.local_node_id != self.expected.local_node_id
        {
            let reason=format!("bus identity/generation changed: expected card {} node {:04x} local_node_id {:04x} generation {}, got card {} node {:04x} local_node_id {:04x} generation {}",self.card,self.expected.node_id,self.expected.local_node_id,self.expected.generation,card,state.node_id,state.local_node_id,state.generation);
            self.invalidate(&reason);
            bail!("{reason}")
        }
        Ok(())
    }
    pub(crate) fn check(&self, fd: &CdevFd) -> Result<BusState> {
        self.ensure_valid()?;
        let result = cached_bus(fd);
        match result {
            Ok((card, state)) => {
                self.compare(card, &state)?;
                Ok(state)
            }
            Err(e) => {
                self.invalidate(format!("GET_INFO failed: {e:#}"));
                Err(e)
            }
        }
    }
    pub(crate) fn observe(&self, event: &Event) -> Result<()> {
        if let Event::BusReset { state, .. } = event {
            self.invalidate(format!(
                "bus reset event generation {} node {:04x}",
                state.generation, state.node_id
            ));
            bail!("bus reset invalidated control and receiver")
        }
        self.ensure_valid()
    }
}
pub struct Device {
    pub(crate) fd: CdevFd,
    pub(crate) path: PathBuf,
    pub info: DeviceInfo,
    pub(crate) epoch: Epoch,
    next_closure: u64,
    pub transaction_events: Vec<Vec<u8>>,
}
impl Device {
    pub fn open(path: impl AsRef<Path>) -> Result<Self> {
        let path = path.as_ref().to_path_buf();
        let fd = open_cdev(&path)?;
        // Only the control fd takes an advisory process lock; RX/IRM fds must
        // remain separately open without recursively locking the same inode.
        if unsafe { libc::flock(fd.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } < 0 {
            return Err(io::Error::last_os_error())
                .context("camera control is locked by another backend");
        }
        let info = device_info(&fd, &path)?;
        let epoch = Epoch::new(info.bus.clone(), info.card, info.rom.identity.guid);
        epoch.register(&fd);
        epoch.check(&fd)?;
        Ok(Self {
            fd,
            path,
            info,
            epoch,
            next_closure: 1,
            transaction_events: Vec::new(),
        })
    }
    pub fn check_generation(&self) -> Result<BusState> {
        self.epoch.check(&self.fd)
    }
    /// The kernel's host-to-node path speed code (S100=0, S200=1, S400=2).
    /// This is not ROM bus_options.max_rec and performs no camera transaction.
    pub fn path_speed(&self) -> Result<u32> {
        self.check_generation()?;
        let speed = unsafe { libc::ioctl(self.fd.as_raw_fd(), abi::GET_SPEED as _) };
        if speed < 0 {
            return Err(io::Error::last_os_error()).context("FW_CDEV_IOC_GET_SPEED");
        }
        self.check_generation()?;
        Ok(speed as u32)
    }
    pub fn invalid_reason(&self) -> Option<String> {
        self.epoch
            .invalid
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .clone()
    }
    pub fn read_quadlet_be(&mut self, offset: u64, timeout: Duration) -> Result<u32> {
        let bytes = self.transaction(4, offset, None, timeout)?;
        Ok(u32::from_be_bytes(bytes.try_into().unwrap()))
    }
    pub fn write_quadlet_be(&mut self, offset: u64, value: u32, timeout: Duration) -> Result<()> {
        self.transaction(0, offset, Some(value.to_be_bytes()), timeout)?;
        Ok(())
    }
    /// One real TCODE_WRITE_BLOCK_REQUEST, preserving caller bytes. max_payload
    /// is the camera's proven asynchronous max_rec limit, not an ISO packet size.
    /// No automatic fragmentation, retries, or command interpretation occurs.
    pub fn write_block(
        &mut self,
        offset: u64,
        data: &[u8],
        max_payload: usize,
        timeout: Duration,
    ) -> Result<()> {
        validate_block_write(offset, data.len(), max_payload, self.path_speed()?)?;
        self.async_transaction(1, offset, data, data.len() as u32, 0, timeout)?;
        Ok(())
    }
    fn transaction(
        &mut self,
        tcode: u32,
        offset: u64,
        data: Option<[u8; 4]>,
        timeout: Duration,
    ) -> Result<Vec<u8>> {
        let bytes = data.unwrap_or([0; 4]);
        self.async_transaction(
            tcode,
            offset,
            if tcode == 0 { &bytes } else { &[] },
            4,
            if tcode == 4 { 4 } else { 0 },
            timeout,
        )
    }
    fn async_transaction(
        &mut self,
        tcode: u32,
        offset: u64,
        bytes: &[u8],
        request_length: u32,
        response_length: usize,
        timeout: Duration,
    ) -> Result<Vec<u8>> {
        ensure!(
            offset < 1u64 << 48
                && offset % 4 == 0
                && offset
                    .checked_add(request_length as u64)
                    .is_some_and(|end| end <= 1u64 << 48),
            "quadlet offset must be aligned in the 48-bit address space"
        );
        // GET_INFO reads the kernel's cached generation; this is not a camera read.
        self.check_generation()?;
        let closure = self.next_closure;
        self.next_closure = self
            .next_closure
            .checked_add(1)
            .context("closure counter exhausted")?;
        let mut request = abi::SendRequest {
            tcode,
            length: request_length,
            offset,
            closure,
            data: if !bytes.is_empty() {
                bytes.as_ptr() as u64
            } else {
                0
            },
            generation: self.epoch.expected.generation,
        };
        if let Err(e) = ioctl(&self.fd, abi::SEND_REQUEST, &mut request) {
            self.epoch
                .invalidate(format!("SEND_REQUEST failed, no retries: {e:#}"));
            return Err(e);
        }
        let raw = match read_event(&self.fd, timeout) {
            Ok(v) => v,
            Err(e) => {
                self.epoch
                    .invalidate(format!("transaction outcome unknown: {e:#}"));
                return Err(e);
            }
        };
        self.transaction_events.push(raw.clone());
        let result = (|| {
            let ev = event::parse(&raw)?;
            self.epoch.observe(&ev)?;
            let data = event::response(ev, closure, response_length)?;
            self.check_generation()?;
            Ok(data)
        })();
        if let Err(ref e) = result {
            self.epoch
                .invalidate(format!("transaction validation failed: {e:#}"));
        }
        result
    }
}

fn validate_block_write(offset: u64, length: usize, max_payload: usize, speed: u32) -> Result<()> {
    ensure!(speed <= 5, "unknown asynchronous path speed code {speed}");
    ensure!(
        max_payload >= 4,
        "proven remote max_payload must be at least four bytes"
    );
    ensure!(
        length >= 4 && length % 4 == 0,
        "block write length must be positive quadlets (at least 4 bytes)"
    );
    // cdev init_request caps asynchronous blocks to 4096 and 512 << speed.
    ensure!(
        length <= max_payload && length <= 4096 && length <= 512usize << speed,
        "block write exceeds remote max_rec, cdev, or path payload limit"
    );
    ensure!(
        offset % 4 == 0
            && offset
                .checked_add(length as u64)
                .is_some_and(|end| end <= 1u64 << 48),
        "block write address is unaligned or exceeds 48 bits"
    );
    Ok(())
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct IsoConfig {
    pub channel: u8,
    pub bandwidth: u32,
    pub slot_count: usize,
    /// Streaming mmap capacity and stride per descriptor; extra coherent header
    /// bytes do not reduce this value or change the queue data pointer step.
    pub slot_size: usize,
    pub interrupt_every: usize,
    pub tags: u32,
}
impl IsoConfig {
    pub fn validate(&self) -> Result<()> {
        ensure!(self.channel < 64, "channel must be 0..63");
        ensure!(
            self.bandwidth > 0 && self.bandwidth <= 4915,
            "IRM bandwidth must be 1..4915 units"
        );
        ensure!(
            self.slot_count > 0 && self.slot_count <= u32::MAX as usize / 4,
            "invalid finite slot count"
        );
        abi::receive_control(
            self.slot_size.try_into().context("slot size exceeds u32")?,
            false,
        )?;
        ensure!(
            self.interrupt_every > 0,
            "interrupt interval must be positive"
        );
        ensure!((1..=15).contains(&self.tags), "ISO tag mask must be 1..15");
        self.slot_size
            .checked_mul(self.slot_count)
            .context("DMA buffer size overflow")?;
        Ok(())
    }
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct QueueProgress {
    pub accepted_this_call: usize,
    pub queued_total: usize,
    pub remaining: usize,
    pub complete: bool,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ResourceAllocation {
    pub mode: String,
    pub handle: u32,
    pub generation: u32,
    pub requested_channels: u64,
    pub channel: i32,
    pub bandwidth: i32,
    pub allocation_event: Vec<u8>,
    pub released: bool,
    pub release_event: Option<Vec<u8>>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RxReady {
    pub guid: u64,
    pub card: u32,
    pub generation: u32,
    pub channel: u8,
    pub queued_slots: usize,
    pub header_size: u32,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Packet {
    pub slot: usize,
    pub offset: usize,
    pub header: IsoHeader,
    pub slot_bytes: Vec<u8>,
    /// Payload prefix from the coherent completion event, trimmed to wire length.
    pub event_payload: Vec<u8>,
    /// Only the valid streaming DMA body prefix, excluding unused slot tail.
    pub dma_payload: Vec<u8>,
    /// Reconstructed wire payload: event_payload followed by dma_payload.
    pub payload: Vec<u8>,
    pub truncated: bool,
    pub a5_payload_bytes: usize,
    pub a5_slot_bytes: usize,
    pub issues: Vec<String>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PacketBatch {
    pub cycle: u32,
    pub raw_event: Vec<u8>,
    pub packets: Vec<Packet>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ReceiveSnapshot {
    pub config: IsoConfig,
    pub header_size: u32,
    pub queued_total: usize,
    pub completed_total: usize,
    pub pending_slots: Vec<usize>,
    pub started: bool,
    pub stopped: bool,
    pub invalid_reason: Option<String>,
    pub bytes: Vec<u8>,
    pub resource: ResourceAllocation,
    pub events: Vec<Vec<u8>>,
}

pub(crate) struct Mapping {
    pub(crate) ptr: NonNull<u8>,
    pub(crate) len: usize,
}
impl Mapping {
    pub(crate) fn new(fd: &CdevFd, len: usize) -> Result<Self> {
        let ptr = unsafe {
            libc::mmap(
                std::ptr::null_mut(),
                len,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd.as_raw_fd(),
                0,
            )
        };
        if ptr == libc::MAP_FAILED {
            return Err(io::Error::last_os_error()).context("firewire mmap");
        }
        let ptr = NonNull::new(ptr.cast()).context("null firewire mmap")?;
        // The receiver is not running. Every unfilled byte is observable.
        unsafe { std::ptr::write_bytes(ptr.as_ptr(), 0xa5, len) };
        Ok(Self { ptr, len })
    }
    pub(crate) fn copy(&self, offset: usize, length: usize) -> Result<Vec<u8>> {
        ensure!(
            offset.checked_add(length).is_some_and(|n| n <= self.len),
            "DMA copy out of bounds"
        );
        // DMA is external to Rust's aliasing model; volatile reads expose bytes.
        Ok((offset..offset + length)
            .map(|i| unsafe { self.ptr.as_ptr().add(i).read_volatile() })
            .collect())
    }
}
impl Drop for Mapping {
    fn drop(&mut self) {
        unsafe {
            libc::munmap(self.ptr.as_ptr().cast(), self.len);
        }
    }
}

pub struct IsoReceiver {
    fd: Option<CdevFd>,
    irm_fd: Option<CdevFd>,
    mapping: Option<Mapping>,
    control_lease: Option<File>,
    epoch: Epoch,
    pub config: IsoConfig,
    pub resource: ResourceAllocation,
    handle: u32,
    header_size: u32,
    descriptors: Vec<u32>,
    queued: usize,
    completed: usize,
    pending: VecDeque<usize>,
    started: bool,
    stopped: bool,
    pub events: Vec<Vec<u8>>,
}
impl IsoReceiver {
    /// Separate RX and IRM fds, both pinned to the control fd's GUID and epoch.
    /// IRM reservations are fd-owned and released by close on every error path.
    /// Kernel automatic IRM reallocation does not authorize new-epoch camera
    /// commands: any reset permanently invalidates the shared application epoch.
    pub fn open(control: &Device, config: IsoConfig, timeout: Duration) -> Result<Self> {
        Self::open_with_header_size(control, config, timeout, 8)
    }
    /// Explicit coherent-prefix diagnosis. Default open uses 8; supported
    /// diagnostic sizes are 16 (8 payload bytes) and 248 (240 payload bytes).
    /// Linux 6.1.141 queue_iso_packet_per_buffer uses PAYLOAD_LENGTH unchanged
    /// for the mmap capacity/stride, while the first header_size-8 payload bytes
    /// are delivered separately through copy_iso_headers in the completion event.
    pub fn open_with_header_size(
        control: &Device,
        config: IsoConfig,
        timeout: Duration,
        header_size: u32,
    ) -> Result<Self> {
        ensure!(
            matches!(header_size, 8 | 16 | 248),
            "supported capture header sizes are 8, 16 and 248"
        );
        abi::validate_receive_header_size(header_size)?;
        config.validate()?;
        control.check_generation()?;
        let control_lease = control.fd.control_lease()?;
        let fd = open_cdev(&control.path)?;
        control.epoch.register(&fd);
        verify_new_fd(&fd, &control.path, &control.epoch)?;
        let irm_fd = open_cdev(&control.path)?;
        control.epoch.register(&irm_fd);
        verify_new_fd(&irm_fd, &control.path, &control.epoch)?;
        let mut context = abi::CreateIsoContext {
            context_type: 1,
            header_size,
            channel: config.channel as u32,
            speed: 0,
            closure: abi::ISO_CLOSURE,
            handle: 0,
        };
        ioctl(&fd, abi::CREATE_ISO_CONTEXT, &mut context)?;
        fd.set_iso_handle(context.handle);
        let buffer_bytes = config
            .slot_count
            .checked_mul(config.slot_size)
            .context("DMA size overflow")?;
        let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
        ensure!(page > 0, "cannot get page size");
        let page = page as usize;
        let mapped_len = buffer_bytes
            .checked_add(page - 1)
            .context("page alignment overflow")?
            / page
            * page;
        let descriptors = (0..config.slot_count)
            .map(|i| {
                abi::receive_control_with_header_size(
                    config.slot_size as u32,
                    (i + 1) % config.interrupt_every == 0 || i + 1 == config.slot_count,
                    header_size,
                )
            })
            .collect::<Result<Vec<_>>>()?;
        let mapping = Mapping::new(&fd, mapped_len)?;
        let resource = ResourceAllocation {
            mode: "fd_owned_kernel_auto_reallocate".into(),
            handle: 0,
            generation: control.epoch.expected.generation,
            requested_channels: 1u64 << config.channel,
            channel: -1,
            bandwidth: 0,
            allocation_event: Vec::new(),
            released: false,
            release_event: None,
        };
        // Construct the RAII owner BEFORE any asynchronous resource allocation:
        // timeout, parse failure and generation failure all close both fds first.
        let mut receiver = Self {
            fd: Some(fd),
            irm_fd: Some(irm_fd),
            mapping: Some(mapping),
            control_lease: Some(control_lease),
            epoch: control.epoch.clone(),
            config,
            resource,
            handle: context.handle,
            header_size,
            descriptors,
            queued: 0,
            completed: 0,
            pending: VecDeque::new(),
            started: false,
            stopped: false,
            events: Vec::new(),
        };
        let irm_fd = receiver.irm_fd.as_ref().unwrap();
        let fd = receiver.fd.as_ref().unwrap();
        let mut allocate = abi::IsoResource {
            closure: abi::IRM_CLOSURE,
            channels: 1u64 << receiver.config.channel,
            bandwidth: receiver.config.bandwidth,
            handle: 0,
        };
        control.epoch.check(irm_fd)?;
        ioctl(irm_fd, abi::ALLOCATE_ISO_RESOURCE, &mut allocate)?;
        receiver.resource.handle = allocate.handle;
        let raw = read_event(irm_fd, timeout).context(
            "fd-owned IRM allocation did not complete; closing fd releases any pending reservation",
        )?;
        let ev = event::parse(&raw)?;
        control.epoch.observe(&ev)?;
        let (channel, bandwidth) = validate_resource(
            ev,
            abi::IRM_CLOSURE,
            abi::EVENT_ISO_RESOURCE_ALLOCATED,
            allocate.handle,
            receiver.config.channel,
            receiver.config.bandwidth,
        )?;
        control.epoch.check(irm_fd)?;
        control.epoch.check(fd)?;
        control.check_generation()?;
        receiver.resource.channel = channel;
        receiver.resource.bandwidth = bandwidth;
        receiver.resource.allocation_event = raw;
        Ok(receiver)
    }
    pub fn check_generation(&self) -> Result<BusState> {
        self.epoch
            .check(self.fd.as_ref().context("receiver closed")?)
    }
    /// One ioctl only. A partial queue is reported precisely, never assumed full.
    /// Repeating this method before start queues only the unaccepted suffix.
    pub fn queue_all(&mut self) -> Result<QueueProgress> {
        ensure!(
            !self.started && !self.stopped,
            "queue only before starting the finite receiver"
        );
        self.check_generation()?;
        if self.queued == self.config.slot_count {
            return Ok(self.progress(0));
        }
        let remaining = self.config.slot_count - self.queued;
        let packets = self.descriptors[self.queued..].as_ptr() as u64;
        let data = unsafe {
            self.mapping
                .as_ref()
                .unwrap()
                .ptr
                .as_ptr()
                .add(self.queued * self.config.slot_size)
        } as u64;
        let size = (remaining * 4) as u32;
        let mut queue = abi::QueueIso {
            packets,
            data,
            size,
            handle: self.handle,
        };
        let count = match ioctl(self.fd.as_ref().unwrap(), abi::QUEUE_ISO, &mut queue) {
            Ok(n) => n as usize,
            Err(e) => {
                self.epoch
                    .invalidate(format!("ISO queue outcome unknown: {e:#}"));
                return Err(e);
            }
        };
        let accepted =
            match queue_accepted(packets, data, size, &queue, self.config.slot_size, count) {
                Ok(n) => n,
                Err(e) => {
                    self.epoch
                        .invalidate(format!("ISO partial queue validation: {e:#}"));
                    return Err(e);
                }
            };
        self.pending.extend(self.queued..self.queued + accepted);
        self.queued += accepted;
        self.check_generation()?;
        Ok(self.progress(accepted))
    }
    fn progress(&self, n: usize) -> QueueProgress {
        QueueProgress {
            accepted_this_call: n,
            queued_total: self.queued,
            remaining: self.config.slot_count - self.queued,
            complete: self.queued == self.config.slot_count,
        }
    }
    /// This returns only after all finite slots are queued and RX has started.
    /// The camera layer must obtain RxReady before issuing camera enable.
    pub fn start(&mut self) -> Result<RxReady> {
        ensure!(
            !self.started && !self.stopped,
            "receiver already started/stopped"
        );
        ensure!(
            self.queued == self.config.slot_count,
            "cannot enable RX with a partial queue"
        );
        self.check_generation()?;
        let mut start = abi::StartIso {
            cycle: -1,
            sync: 0,
            tags: self.config.tags,
            handle: self.handle,
        };
        if let Err(e) = ioctl(self.fd.as_ref().unwrap(), abi::START_ISO, &mut start) {
            self.epoch.invalidate(format!("RX start failed: {e:#}"));
            return Err(e);
        }
        self.fd.as_ref().unwrap().inner.mark_started();
        self.started = true;
        self.check_generation()?;
        Ok(RxReady {
            guid: self.epoch.guid,
            card: self.epoch.card,
            generation: self.epoch.expected.generation,
            channel: self.config.channel,
            queued_slots: self.queued,
            header_size: self.header_size,
        })
    }
    /// Retains complete payload buffers. No slots are ever recycled.
    pub fn next_batch(&mut self, timeout: Duration) -> Result<PacketBatch> {
        self.poll_batch(timeout)?.context("event timeout")
    }
    /// A normal idle interval returns None and does not invalidate the epoch.
    /// Use bounded intervals in the acquisition layer for cancellation/deadlines.
    pub fn poll_batch(&mut self, timeout: Duration) -> Result<Option<PacketBatch>> {
        ensure!(self.started, "receiver has not started");
        self.check_generation()?;
        let raw = match poll_event(self.fd.as_ref().unwrap(), timeout) {
            Ok(Some(raw)) => raw,
            Ok(None) => {
                self.check_generation()?;
                return Ok(None);
            }
            Err(e) => {
                self.epoch.invalidate(format!("RX event I/O failed: {e:#}"));
                return Err(e);
            }
        };
        self.events.push(raw.clone());
        let result = (|| {
            let ev = event::parse_with_iso_header_size(&raw, self.header_size)?;
            self.epoch.observe(&ev)?;
            let (cycle, headers) = match ev {
                Event::IsoInterrupt {
                    closure,
                    cycle,
                    headers,
                } => {
                    ensure!(closure == abi::ISO_CLOSURE, "ISO closure mismatch");
                    (cycle, headers)
                }
                other => bail!("unexpected RX event: {other:?}"),
            };
            ensure!(
                headers.len() <= self.pending.len(),
                "completion count exceeds accepted queued slots"
            );
            let mut packets = Vec::with_capacity(headers.len());
            for header in headers {
                let slot = self.pending.pop_front().unwrap();
                let offset = slot * self.config.slot_size;
                let slot_bytes = self
                    .mapping
                    .as_ref()
                    .unwrap()
                    .copy(offset, self.config.slot_size)?;
                packets.push(packet_from_slot(
                    slot,
                    offset,
                    header,
                    slot_bytes,
                    self.config.channel,
                ));
                self.completed += 1;
            }
            self.check_generation()?;
            Ok(Some(PacketBatch {
                cycle,
                raw_event: raw,
                packets,
            }))
        })();
        if let Err(ref e) = result {
            self.epoch
                .invalidate(format!("RX completion validation failed: {e:#}"));
        }
        result
    }
    /// Flush completed headers; caller can then drain next_batch even after stop.
    pub fn flush(&mut self) -> Result<()> {
        let mut handle = abi::Handle {
            handle: self.handle,
        };
        ioctl(
            self.fd.as_ref().context("receiver closed")?,
            abi::FLUSH_ISO,
            &mut handle,
        )?;
        Ok(())
    }
    /// Always allowed, including after epoch invalidation. No camera writes.
    /// An already closed fd is successful only if STOP was previously confirmed.
    pub fn stop(&mut self) -> Result<()> {
        if self.stopped {
            return Ok(());
        }
        let fd = self.fd.as_ref().context("receiver closed")?;
        fd.inner.stop_iso()?;
        self.stopped = true;
        Ok(())
    }
    /// Requires stopped DMA, and includes every mapped byte, including unfinished
    /// slots and page padding. Refuses to read mapped memory unless STOP was
    /// confirmed; closing the fd or losing the node alone is insufficient.
    /// Previously delivered packet data and events remain with the caller.
    /// A5 counts are diagnostics, never image validity.
    pub fn snapshot(&self) -> Result<ReceiveSnapshot> {
        self.fd
            .as_ref()
            .context("receiver closed before snapshot")?
            .inner
            .ensure_stop_confirmed()?;
        ensure!(
            self.stopped,
            "stop RX before taking a coherent full-buffer snapshot"
        );
        Ok(ReceiveSnapshot {
            config: self.config.clone(),
            header_size: self.header_size,
            queued_total: self.queued,
            completed_total: self.completed,
            pending_slots: self.pending.iter().copied().collect(),
            started: self.started,
            stopped: self.stopped,
            invalid_reason: self
                .epoch
                .invalid
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .clone(),
            bytes: self
                .mapping
                .as_ref()
                .context("receiver unmapped")?
                .copy(0, self.mapping.as_ref().unwrap().len)?,
            resource: self.resource.clone(),
            events: self.events.clone(),
        })
    }
    /// Explicitly release a kernel-owned handle after camera disable/settling.
    /// Close also releases it, including on timeout and invalidated epochs.
    pub fn release_resources(&mut self, timeout: Duration) -> Result<()> {
        ensure!(
            self.stopped,
            "stop receiver before releasing IRM reservation"
        );
        self.fd
            .as_ref()
            .context("receiver closed before IRM release")?
            .inner
            .ensure_stop_confirmed()?;
        if self.resource.released {
            return Ok(());
        }
        let fd = self.irm_fd.as_ref().context("IRM fd closed")?;
        self.epoch.check(fd)?;
        let mut release = abi::Handle {
            handle: self.resource.handle,
        };
        ioctl(fd, abi::DEALLOCATE_ISO_RESOURCE, &mut release)?;
        let raw = read_event(fd, timeout)?;
        self.resource.release_event = Some(raw.clone());
        let ev = event::parse(&raw)?;
        self.epoch.observe(&ev)?;
        validate_resource(
            ev,
            abi::IRM_CLOSURE,
            abi::EVENT_ISO_RESOURCE_DEALLOCATED,
            self.resource.handle,
            self.config.channel,
            self.config.bandwidth,
        )?;
        self.epoch.check(fd)?;
        self.resource.released = true;
        Ok(())
    }
    /// Explicit close for callers that need cleanup errors. Drop repeats STOP if
    /// necessary and always closes cdev fds before unmapping the DMA buffer.
    /// The control lock lease is released last, even when STOP failed.
    pub fn finish(mut self) -> Result<()> {
        let result = self.stop();
        self.fd.take();
        self.irm_fd.take();
        self.mapping.take();
        self.control_lease.take();
        result
    }
}
impl Drop for IsoReceiver {
    fn drop(&mut self) {
        let _ = self.stop();
        drop(self.fd.take());
        drop(self.irm_fd.take());
        drop(self.mapping.take());
        drop(self.control_lease.take());
    }
}

pub fn packet_from_slot(
    slot: usize,
    offset: usize,
    header: IsoHeader,
    slot_bytes: Vec<u8>,
    channel: u8,
) -> Packet {
    let length = header.data_length as usize;
    let event_length = length.min(header.extra_bytes.len());
    let event_payload = header.extra_bytes[..event_length].to_vec();
    let body_length = length - event_length;
    let truncated = body_length > slot_bytes.len();
    let dma_payload = slot_bytes[..body_length.min(slot_bytes.len())].to_vec();
    let mut payload = Vec::with_capacity(event_payload.len() + dma_payload.len());
    payload.extend_from_slice(&event_payload);
    payload.extend_from_slice(&dma_payload);
    let mut issues = Vec::new();
    if truncated {
        issues.push("payload_exceeds_slot_capacity".into())
    }
    if header.channel != channel {
        issues.push("unexpected_channel".into())
    }
    if header.tcode != 10 {
        issues.push("unexpected_tcode".into())
    }
    if header.cycle_count >= 8000 {
        issues.push("invalid_cycle_count".into())
    }
    let a5_payload_bytes = payload.iter().filter(|&&b| b == 0xa5).count();
    let a5_slot_bytes = slot_bytes.iter().filter(|&&b| b == 0xa5).count();
    Packet {
        slot,
        offset,
        header,
        slot_bytes,
        event_payload,
        dma_payload,
        payload,
        truncated,
        a5_payload_bytes,
        a5_slot_bytes,
        issues,
    }
}
pub(crate) fn queue_accepted(
    before_packets: u64,
    before_data: u64,
    before_size: u32,
    after: &abi::QueueIso,
    slot_size: usize,
    return_count: usize,
) -> Result<usize> {
    ensure!(
        after.size <= before_size && (before_size - after.size) % 4 == 0,
        "invalid queue size mutation"
    );
    let accepted = ((before_size - after.size) / 4) as usize;
    ensure!(
        after.packets == before_packets + (accepted * 4) as u64,
        "queue packet pointer mutation disagrees with accepted size"
    );
    ensure!(
        after.data == before_data + (accepted * slot_size) as u64,
        "queue DMA pointer mutation disagrees with accepted size"
    );
    ensure!(
        return_count == accepted,
        "queue return count {return_count} disagrees with accepted descriptors {accepted}"
    );
    Ok(accepted)
}
pub(crate) fn validate_resource(
    event: Event,
    expected_closure: u64,
    expected_type: u32,
    expected_handle: u32,
    expected_channel: u8,
    expected_bandwidth: u32,
) -> Result<(i32, i32)> {
    match event {
        Event::Resource {
            closure,
            event_type,
            handle,
            channel,
            bandwidth,
        } => {
            ensure!(
                closure == expected_closure && event_type == expected_type,
                "IRM event closure/type mismatch"
            );
            ensure!(handle == expected_handle, "IRM event handle mismatch");
            ensure!(channel==expected_channel as i32 && bandwidth==expected_bandwidth as i32,"IRM allocation/release failed or partial: channel={channel}, bandwidth={bandwidth}");
            Ok((channel, bandwidth))
        }
        other => bail!("expected IRM resource event, got {other:?}"),
    }
}
pub(crate) fn verify_new_fd(fd: &CdevFd, path: &Path, epoch: &Epoch) -> Result<()> {
    let info = device_info(fd, path)?;
    if info.rom.identity.guid != epoch.guid {
        epoch.invalidate("new fd GUID differs from pinned target");
        bail!("new fd target GUID mismatch")
    }
    epoch.compare(info.card, &info.bus)?;
    epoch.check(fd)?;
    Ok(())
}
pub(crate) fn open_cdev(path: &Path) -> Result<CdevFd> {
    ensure!(
        cfg!(target_os = "linux"),
        "firewire-cdev transport requires Linux; parsers/tests are portable"
    );
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open(path)
        .with_context(|| format!("open {}", path.display()))?;
    Ok(CdevFd::from_file(file))
}
fn device_info(fd: &CdevFd, path: &Path) -> Result<DeviceInfo> {
    let mut rom = vec![0u8; 4096];
    let mut bus = abi::BusReset::default();
    let mut info = abi::GetInfo {
        version: abi::CLIENT_VERSION,
        rom_length: rom.len() as u32,
        rom: rom.as_mut_ptr() as u64,
        bus_reset: &mut bus as *mut _ as u64,
        bus_reset_closure: abi::RESET_CLOSURE,
        card: 0,
    };
    ioctl(fd, abi::GET_INFO, &mut info)?;
    ensure!(
        info.version >= 5,
        "kernel cdev ABI {} lacks required ABI5 completion semantics",
        info.version
    );
    ensure!(
        (info.rom_length as usize) <= rom.len(),
        "kernel ROM exceeds allocated 4096-byte buffer"
    );
    rom.truncate(info.rom_length as usize);
    ensure!(
        bus.closure == abi::RESET_CLOSURE && bus.event_type == abi::EVENT_BUS_RESET,
        "GET_INFO returned invalid bus reset state"
    );
    Ok(DeviceInfo {
        path: path.display().to_string(),
        abi_version: info.version,
        card: info.card,
        bus: bus.into(),
        rom: Rom::from_cdev_native_bytes(&rom)?,
    })
}
fn cached_bus(fd: &CdevFd) -> Result<(u32, BusState)> {
    let mut bus = abi::BusReset::default();
    let mut info = abi::GetInfo {
        version: abi::CLIENT_VERSION,
        bus_reset: &mut bus as *mut _ as u64,
        bus_reset_closure: abi::RESET_CLOSURE,
        ..Default::default()
    };
    ioctl(fd, abi::GET_INFO, &mut info)?;
    ensure!(
        bus.closure == abi::RESET_CLOSURE && bus.event_type == abi::EVENT_BUS_RESET,
        "invalid cached bus state"
    );
    Ok((info.card, bus.into()))
}
pub(crate) fn ioctl<T>(fd: &CdevFd, request: u64, arg: &mut T) -> Result<i32> {
    ensure!(
        cfg!(target_os = "linux"),
        "Linux ioctl unavailable on this OS"
    );
    ensure!(
        fd.as_raw_fd() >= 0,
        "cdev fd closed after epoch invalidation"
    );
    let result = unsafe { libc::ioctl(fd.as_raw_fd(), request as _, arg as *mut T) };
    if result < 0 {
        return Err(io::Error::last_os_error()).with_context(|| format!("ioctl {request:#x}"));
    }
    Ok(result)
}
pub(crate) fn read_event(fd: &CdevFd, timeout: Duration) -> Result<Vec<u8>> {
    poll_event(fd, timeout)?.context("event timeout")
}
pub(crate) fn poll_event(fd: &CdevFd, timeout: Duration) -> Result<Option<Vec<u8>>> {
    ensure!(
        fd.as_raw_fd() >= 0,
        "cdev fd closed after epoch invalidation"
    );
    let deadline = Instant::now()
        .checked_add(timeout)
        .context("event deadline overflow")?;
    let mut attempted = false;
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        if attempted && left.is_zero() {
            return Ok(None);
        }
        let mut poll = libc::pollfd {
            fd: fd.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        let millis = if left.is_zero() {
            0
        } else {
            left.as_millis().saturating_add(1).min(i32::MAX as u128) as i32
        };
        attempted = true;
        let result = unsafe { libc::poll(&mut poll, 1, millis) };
        if result < 0 {
            let err = io::Error::last_os_error();
            if err.kind() == io::ErrorKind::Interrupted {
                continue;
            }
            return Err(err).context("cdev poll");
        }
        if result == 0 {
            return Ok(None);
        }
        ensure!(
            poll.revents & (libc::POLLERR | libc::POLLHUP | libc::POLLNVAL) == 0,
            "cdev poll failed: revents={:#x}",
            poll.revents
        );
        if poll.revents & libc::POLLIN == 0 {
            continue;
        }
        // ABI5 ISO headers are kernel-page bounded; 1 MiB also comfortably fits
        // response and resource events. Reading short would DISCARD the suffix.
        let mut raw = vec![0u8; 1024 * 1024];
        let size = unsafe { libc::read(fd.as_raw_fd(), raw.as_mut_ptr().cast(), raw.len()) };
        if size < 0 {
            let err = io::Error::last_os_error();
            if matches!(
                err.kind(),
                io::ErrorKind::Interrupted | io::ErrorKind::WouldBlock
            ) {
                continue;
            }
            return Err(err).context("cdev read");
        }
        ensure!(size > 0, "cdev EOF");
        ensure!(
            (size as usize) < raw.len(),
            "event hit read capacity; possible truncation"
        );
        raw.truncate(size as usize);
        return Ok(Some(raw));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn block_write_obeys_async_path_and_remote_limits() {
        validate_block_write(0xffff_f000_0000, 24, 512, 0).unwrap();
        validate_block_write(0, 512, 1024, 0).unwrap();
        validate_block_write(0, 2048, 4096, 2).unwrap();
        for (offset, length, remote, speed) in [
            (0, 3, 512, 0),
            (1, 4, 512, 0),
            (0, 516, 1024, 0),
            (0, 1536, 1024, 2),
            (0, 4100, 8192, 5),
            ((1u64 << 48) - 4, 8, 512, 0),
            (0, 4, 2, 0),
            (0, 4, 512, 6),
        ] {
            assert!(validate_block_write(offset, length, remote, speed).is_err());
        }
    }
    fn bus() -> BusState {
        BusState {
            node_id: 0xffc1,
            local_node_id: 0xffc0,
            bm_node_id: 0xffc0,
            irm_node_id: 0xffc0,
            root_node_id: 0xffc1,
            generation: 9,
        }
    }
    fn fake_receiver() -> IsoReceiver {
        let fd = CdevFd::from_file(File::open("/dev/null").unwrap());
        fd.set_iso_handle(0);
        let epoch = Epoch {
            expected: bus(),
            card: 1,
            guid: 42,
            invalid: Arc::new(Mutex::new(None)),
            fds: Arc::new(Mutex::new(Vec::new())),
        };
        epoch.register(&fd);
        let len = 4096;
        let memory = unsafe {
            libc::mmap(
                std::ptr::null_mut(),
                len,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_PRIVATE | libc::MAP_ANON,
                -1,
                0,
            )
        };
        assert_ne!(memory, libc::MAP_FAILED);
        let mapping = Mapping {
            ptr: NonNull::new(memory.cast()).unwrap(),
            len,
        };
        unsafe { std::ptr::write_bytes(mapping.ptr.as_ptr(), 0xa5, len) };
        IsoReceiver {
            fd: Some(fd),
            irm_fd: None,
            mapping: Some(mapping),
            control_lease: None,
            epoch,
            config: IsoConfig {
                channel: 0,
                bandwidth: 1,
                slot_count: 1,
                slot_size: 4,
                interrupt_every: 1,
                tags: 15,
            },
            resource: ResourceAllocation {
                mode: "test".into(),
                handle: 0,
                generation: 9,
                requested_channels: 1,
                channel: 0,
                bandwidth: 1,
                allocation_event: Vec::new(),
                released: false,
                release_event: None,
            },
            handle: 0,
            header_size: 8,
            descriptors: vec![0x08010004],
            queued: 1,
            completed: 0,
            pending: VecDeque::from([0]),
            started: true,
            stopped: false,
            events: vec![vec![0x12, 0x34]],
        }
    }
    #[test]
    fn failed_stop_then_closed_fd_never_becomes_a_coherent_snapshot() {
        let mut rx = fake_receiver();
        assert!(rx.stop().is_err()); // /dev/null deterministically rejects STOP.
        assert!(!rx.stopped);
        rx.epoch.invalidate("test reset after failed STOP");
        assert_eq!(rx.fd.as_ref().unwrap().as_raw_fd(), -1);
        let error = rx.stop().unwrap_err().to_string();
        assert!(error.contains("unconfirmed"));
        assert!(error.contains("STOP_ISO failed"));
        assert!(rx
            .snapshot()
            .unwrap_err()
            .to_string()
            .contains("snapshot refused"));
        // Even a stale high-level flag must not bypass the kernel confirmation.
        rx.stopped = true;
        assert!(rx.snapshot().is_err());
        assert_eq!(rx.events, vec![vec![0x12, 0x34]]);
    }
    #[test]
    fn confirmed_stop_survives_fd_close_and_allows_snapshot() {
        let mut rx = fake_receiver();
        // Model a successful kernel STOP result, then exercise actual fd close.
        rx.fd
            .as_ref()
            .unwrap()
            .inner
            .stop_status
            .lock()
            .unwrap()
            .confirmed = true;
        rx.epoch.invalidate("test reset after successful STOP");
        assert_eq!(rx.fd.as_ref().unwrap().as_raw_fd(), -1);
        rx.stop().unwrap();
        let snapshot = rx.snapshot().unwrap();
        assert_eq!(snapshot.bytes, vec![0xa5; 4096]);
        assert!(snapshot.stopped);
    }
    #[test]
    fn receiver_retains_control_flock_after_device_drop_and_epoch_close() {
        let path = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("target")
            .join(format!(
                "transport-lock-{}-{}",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_nanos()
            ));
        let file = OpenOptions::new()
            .create_new(true)
            .read(true)
            .write(true)
            .open(&path)
            .unwrap();
        assert_eq!(
            unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
        let fd = CdevFd::from_file(file);
        let epoch = Epoch {
            expected: bus(),
            card: 1,
            guid: 42,
            invalid: Arc::new(Mutex::new(None)),
            fds: Arc::new(Mutex::new(Vec::new())),
        };
        epoch.register(&fd);
        let control = Device {
            fd,
            path: path.clone(),
            info: DeviceInfo {
                path: path.display().to_string(),
                abi_version: 5,
                card: 1,
                bus: bus(),
                rom: Rom::from_quadlets(crate::rom::fixture()).unwrap(),
            },
            epoch,
            next_closure: 1,
            transaction_events: Vec::new(),
        };
        let mut rx = fake_receiver();
        rx.control_lease = Some(control.fd.control_lease().unwrap());
        rx.epoch = control.epoch.clone();
        rx.epoch.register(rx.fd.as_ref().unwrap());
        let contender = OpenOptions::new()
            .read(true)
            .write(true)
            .open(&path)
            .unwrap();
        drop(control);
        assert_eq!(
            unsafe { libc::flock(contender.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            -1
        );
        rx.epoch.invalidate("reset while receiver still owns a VMA");
        assert_eq!(
            unsafe { libc::flock(contender.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            -1
        );
        assert!(rx.stop().is_err());
        assert!(rx.snapshot().is_err());
        drop(rx); // close fd -> unmap VMA -> release control lease, despite STOP error.
        assert_eq!(
            unsafe { libc::flock(contender.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
        drop(contender);
        std::fs::remove_file(path).unwrap();
    }
    #[test]
    fn reset_or_generation_change_permanently_invalidates_both_handles() {
        let e = Epoch {
            expected: bus(),
            card: 1,
            guid: 42,
            invalid: Arc::new(Mutex::new(None)),
            fds: Arc::new(Mutex::new(Vec::new())),
        };
        let other = e.clone();
        let mut new = bus();
        new.generation = 10;
        assert!(e.compare(1, &new).is_err());
        assert!(other.compare(1, &bus()).is_err());
        assert!(e.ensure_valid().is_err());
    }
    #[test]
    fn local_node_only_change_is_rejected_and_both_values_are_reported() {
        let epoch = Epoch::new(bus(), 1, 42);
        let mut changed = bus();
        changed.local_node_id = 0xffc2;
        let error = epoch.compare(1, &changed).unwrap_err().to_string();
        assert!(error.contains("expected card 1 node ffc1 local_node_id ffc0 generation 9"));
        assert!(error.contains("got card 1 node ffc1 local_node_id ffc2 generation 9"));
        assert!(epoch.ensure_valid().is_err());
    }
    #[test]
    fn reset_event_invalidates_even_if_generation_field_repeats() {
        let e = Epoch {
            expected: bus(),
            card: 1,
            guid: 42,
            invalid: Arc::new(Mutex::new(None)),
            fds: Arc::new(Mutex::new(Vec::new())),
        };
        assert!(e
            .observe(&Event::BusReset {
                closure: 0,
                state: bus()
            })
            .is_err());
    }
    #[test]
    fn partial_queue_checks_all_three_mutated_fields_and_return_count() {
        let mut q = abi::QueueIso {
            packets: 1008,
            data: 4096 + 2 * 8192,
            size: 12,
            handle: 0,
        };
        assert_eq!(queue_accepted(1000, 4096, 20, &q, 8192, 2).unwrap(), 2);
        q.data += 4;
        assert!(queue_accepted(1000, 4096, 20, &q, 8192, 2).is_err());
        q.data -= 4;
        assert!(queue_accepted(1000, 4096, 20, &q, 8192, 3).is_err());
        q.size = 13;
        assert!(queue_accepted(1000, 4096, 20, &q, 8192, 2).is_err());
    }
    #[test]
    fn packet_keeps_full_slot_and_does_not_treat_a5_as_validity() {
        let mut h = IsoHeader::parse([0, 3, 0, 0xa0, 0, 0, 0, 1]);
        h.channel = 2;
        let p = packet_from_slot(7, 28, h, vec![1, 0xa5, 3, 0xa5], 2);
        assert_eq!(p.payload, vec![1, 0xa5, 3]);
        assert_eq!(p.slot_bytes.len(), 4);
        assert_eq!((p.a5_payload_bytes, p.a5_slot_bytes), (1, 2));
        assert!(!p.truncated);
        assert!(p.issues.is_empty());
    }
    #[test]
    fn packet_reports_overflow_but_preserves_available_bytes() {
        let h = IsoHeader::parse([0, 8, 0, 0xa0, 0, 0, 0, 1]);
        let p = packet_from_slot(0, 0, h, vec![0xa5; 4], 0);
        assert!(p.truncated);
        assert_eq!(p.payload.len(), 4);
        assert_eq!(p.issues, ["payload_exceeds_slot_capacity"]);
    }
    fn split_test_packet(wire: &[u8], header_size: u32, slot_size: usize) -> Packet {
        let prefix = (header_size as usize - 8).min(wire.len());
        let iso = ((wire.len() as u32) << 16) | (1 << 14) | (3 << 8) | (10 << 4) | 5;
        let mut record = iso.to_be_bytes().to_vec();
        record.extend(1u32.to_be_bytes());
        record.extend_from_slice(&wire[..prefix]);
        record.resize(header_size as usize, 0xee);
        let header = IsoHeader::parse_record(&record, header_size).unwrap();
        let mut slot = vec![0xa5; slot_size];
        let n = (wire.len() - prefix).min(slot_size);
        slot[..n].copy_from_slice(&wire[prefix..prefix + n]);
        packet_from_slot(2, 2 * slot_size, header, slot, 3)
    }
    #[test]
    fn header8_16_248_restore_wire_tag_sequence_and_exclude_dma_tail() {
        let mut wire: Vec<u8> = (0..4096).map(|i| (i % 127 + 1) as u8).collect();
        wire[..4].copy_from_slice(&0x40012345u32.to_be_bytes());
        for size in [8, 16, 248] {
            let packet = split_test_packet(&wire, size, 4096);
            let prefix = size as usize - 8;
            assert_eq!(packet.payload, wire);
            assert_eq!(
                u32::from_be_bytes(packet.payload[..4].try_into().unwrap()),
                0x40012345
            );
            assert_eq!(
                (
                    packet.header.tag,
                    packet.header.channel,
                    packet.header.tcode,
                    packet.header.sy
                ),
                (1, 3, 10, 5)
            );
            assert_eq!(packet.event_payload, wire[..prefix]);
            assert_eq!(packet.dma_payload, wire[prefix..]);
            assert_eq!(packet.a5_payload_bytes, 0);
            assert_eq!(packet.a5_slot_bytes, prefix);
            assert_eq!(packet.slot_bytes.len(), 4096);
            assert_eq!(&packet.slot_bytes[4096 - prefix..], vec![0xa5; prefix]);
            assert!(!packet.truncated);
        }
    }
    #[test]
    fn short_packet_does_not_include_extra_event_bytes_or_any_dma_bytes() {
        for size in [16, 248] {
            let wire = vec![0x40, 0, 0, 2];
            let packet = split_test_packet(&wire, size, 4096);
            assert_eq!(packet.payload, wire);
            assert_eq!(packet.event_payload, wire);
            assert!(packet.dma_payload.is_empty());
            assert_eq!(packet.header.extra_bytes.len(), size as usize - 8);
            assert_eq!(packet.a5_slot_bytes, 4096);
            assert!(!packet.truncated);
        }
    }
    #[test]
    fn combined_event_and_dma_capacity_controls_truncation() {
        let wire = vec![0x31; 20];
        let packet = split_test_packet(&wire, 16, 4);
        assert!(packet.truncated);
        assert_eq!(packet.event_payload.len(), 8);
        assert_eq!(packet.dma_payload.len(), 4);
        assert_eq!(packet.payload, wire[..12]);
        let mut wire = vec![0x31; 20];
        wire[0] = 0xa5;
        wire[8] = 0xa5;
        let packet = split_test_packet(&wire, 16, 32);
        assert_eq!(packet.payload, wire);
        assert_eq!(packet.a5_payload_bytes, 2);
        assert_eq!(packet.a5_slot_bytes, 21);
    }
    #[test]
    fn extended_header_keeps_queue_data_stride_equal_to_payload_capacity() {
        for header_size in [8, 16, 248] {
            let control = abi::receive_control_with_header_size(4096, true, header_size).unwrap();
            assert_eq!(control >> 24, header_size);
            assert_eq!(control & 0xffff, 4096);
            let after = abi::QueueIso {
                packets: 1008,
                data: 8192 + 2 * 4096,
                size: 4,
                handle: 0,
            };
            assert_eq!(queue_accepted(1000, 8192, 12, &after, 4096, 2).unwrap(), 2);
        }
    }
    #[test]
    fn rejects_failed_and_partial_irm_outcomes() {
        for (channel, bandwidth) in [(-1, 0), (3, 0), (2, 10)] {
            assert!(validate_resource(
                Event::Resource {
                    closure: abi::IRM_CLOSURE,
                    event_type: 4,
                    handle: 7,
                    channel,
                    bandwidth
                },
                abi::IRM_CLOSURE,
                4,
                7,
                3,
                10
            )
            .is_err());
        }
    }
    #[test]
    fn mismatched_resource_handle_is_never_accepted() {
        assert!(validate_resource(
            Event::Resource {
                closure: abi::IRM_CLOSURE,
                event_type: 4,
                handle: 8,
                channel: 3,
                bandwidth: 10
            },
            abi::IRM_CLOSURE,
            4,
            7,
            3,
            10
        )
        .is_err());
    }
    #[test]
    fn invalidation_closes_every_registered_fd() {
        let e = Epoch {
            expected: bus(),
            card: 1,
            guid: 42,
            invalid: Arc::new(Mutex::new(None)),
            fds: Arc::new(Mutex::new(Vec::new())),
        };
        let a = CdevFd::from_file(File::open("/dev/null").unwrap());
        let b = CdevFd::from_file(File::open("/dev/null").unwrap());
        e.register(&a);
        e.register(&b);
        e.invalidate("test reset");
        assert_eq!(a.as_raw_fd(), -1);
        assert_eq!(b.as_raw_fd(), -1);
        e.invalidate("second reset");
        assert_eq!(a.as_raw_fd(), -1);
    }
    #[test]
    fn normal_empty_poll_is_none_and_ready_event_is_preserved() {
        use std::io::Write;
        use std::os::fd::FromRawFd;
        let mut pipes = [-1; 2];
        assert_eq!(unsafe { libc::pipe(pipes.as_mut_ptr()) }, 0);
        let reader = CdevFd::from_file(unsafe { File::from_raw_fd(pipes[0]) });
        let mut writer = unsafe { File::from_raw_fd(pipes[1]) };
        assert!(poll_event(&reader, Duration::ZERO).unwrap().is_none());
        let mut event = 5u64.to_ne_bytes().to_vec();
        event.extend(1u32.to_ne_bytes());
        event.extend(0u32.to_ne_bytes());
        event.extend(4u32.to_ne_bytes());
        event.extend([1, 2, 3, 4]);
        writer.write_all(&event).unwrap();
        assert_eq!(poll_event(&reader, Duration::ZERO).unwrap().unwrap(), event);
    }
}
