//! Bounded, fd-owned asynchronous receive regions. No camera commands.
//!
//! Open this service BEFORE telling the camera an address. Identity is pinned to
//! Device, not configurable by the caller. Each REQUEST2 is retained in full and
//! gets at most one explicit response ioctl. No explicit response is sent for a
//! stale generation. Normal idle polls return None; cancellation/deadline closes
//! the service.
//!
//! Only write requests use SEND_RESPONSE, whose cdev response length is zero for
//! writes. Unsupported reads/locks are recorded and the independent fd is closed
//! without consuming their pending handles. Linux release_request then owns the
//! CONFLICT_ERROR cleanup. We do not send an explicit TYPE_ERROR for these tcodes:
//! even error rcodes require a nonzero cdev response buffer for read/lock requests,
//! and ioctl_send_response consumes the handle before checking that length.
use crate::{
    abi,
    event::{self, Event, Request2},
    transport::{self, CdevFd, Device, Epoch},
};
use anyhow::{bail, ensure, Context, Result};
use serde::{Deserialize, Serialize};
use std::{
    fs::File,
    time::{Duration, Instant},
};

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AsyncRegionConfig {
    pub offset: u64,
    pub length: u32,
    pub max_request_bytes: u32,
}
impl AsyncRegionConfig {
    pub fn validate(&self) -> Result<()> {
        ensure!(
            self.length > 0 && self.length % 4 == 0 && self.offset % 4 == 0,
            "async region offset/length must be nonempty quadlets"
        );
        ensure!(
            self.offset
                .checked_add(self.length as u64)
                .is_some_and(|end| end <= 1u64 << 48),
            "async region exceeds 48-bit address space"
        );
        ensure!(
            self.max_request_bytes > 0
                && self.max_request_bytes <= 65535
                && self.max_request_bytes <= self.length,
            "async max_request_bytes must be 1..min(region length,65535)"
        );
        Ok(())
    }
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AsyncRegionInfo {
    pub offset: u64,
    pub length: u32,
    pub max_request_bytes: u32,
    pub handle: u32,
    pub closure: u64,
    pub guid: u64,
    pub card: u32,
    pub generation: u32,
    pub source_node_id: u32,
    pub destination_node_id: u32,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AsyncResponseRecord {
    pub handle: u32,
    pub rcode: u32,
    pub length: u32,
    pub completed: bool,
    pub error: Option<String>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AsyncRequestRecord {
    pub raw_event: Vec<u8>,
    pub request: Request2,
    pub accepted: bool,
    pub rejection: Option<String>,
    pub response: Option<AsyncResponseRecord>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AsyncWrite {
    pub raw_event: Vec<u8>,
    pub request: Request2,
    pub response: AsyncResponseRecord,
}

pub struct AsyncRegion {
    fd: Option<CdevFd>,
    control_lease: Option<File>,
    epoch: Epoch,
    pub info: AsyncRegionInfo,
    // Operational binding is private. The public info is an evidence snapshot;
    // changing it cannot broaden allowed nodes, addresses, lengths, or handles.
    binding: AsyncRegionInfo,
    pub records: Vec<AsyncRequestRecord>,
    pub events: Vec<Vec<u8>>,
    deadline: Instant,
    allocated: bool,
    closed: bool,
    faulted: bool,
    cancelled: bool,
}
impl AsyncRegion {
    /// Synchronously register an exact range. No auto-placement, retries, camera
    /// transactions, or magic protocol addresses. timeout is the service's total
    /// lifetime, beginning before allocation, not a single poll timeout.
    pub fn open(control: &Device, config: AsyncRegionConfig, timeout: Duration) -> Result<Self> {
        config.validate()?;
        ensure!(
            !timeout.is_zero(),
            "async service lifetime must be positive"
        );
        let deadline = Instant::now()
            .checked_add(timeout)
            .context("async deadline overflow")?;
        control.check_generation()?;
        let control_lease = control.fd.control_lease()?;
        let fd = transport::open_cdev(&control.path)?;
        control.epoch.register(&fd);
        transport::verify_new_fd(&fd, &control.path, &control.epoch)?;
        let info = AsyncRegionInfo {
            offset: config.offset,
            length: config.length,
            max_request_bytes: config.max_request_bytes,
            handle: 0,
            closure: abi::ASYNC_REGION_CLOSURE,
            guid: control.epoch.guid,
            card: control.epoch.card,
            generation: control.epoch.expected.generation,
            source_node_id: control.epoch.expected.node_id,
            destination_node_id: control.epoch.expected.local_node_id,
        };
        let mut service = Self {
            fd: Some(fd),
            control_lease: Some(control_lease),
            epoch: control.epoch.clone(),
            binding: info.clone(),
            info,
            records: Vec::new(),
            events: Vec::new(),
            deadline,
            allocated: false,
            closed: false,
            faulted: false,
            cancelled: false,
        };
        let mut allocation = abi::Allocate {
            offset: config.offset,
            closure: abi::ASYNC_REGION_CLOSURE,
            length: config.length,
            handle: 0,
            region_end: config.offset + config.length as u64,
        };
        transport::ioctl(service.fd.as_ref().unwrap(), abi::ALLOCATE, &mut allocation)?;
        service.allocated = true;
        service.info.handle = allocation.handle;
        service.binding.handle = allocation.handle;
        ensure!(
            allocation.offset == config.offset,
            "kernel moved the exact async receive region"
        );
        service.epoch.check(service.fd.as_ref().unwrap())?;
        ensure!(
            Instant::now() < deadline,
            "async service allocation exceeded lifetime"
        );
        Ok(service)
    }
    /// Poll once. Caller can check cancellation between bounded polls; cancel()
    /// deallocates immediately. Rejected writes are retained and error-replied at
    /// most once if their epoch is current. Unsupported read/lock requests receive
    /// no SEND_RESPONSE: close preserves kernel pending-handle conflict cleanup.
    /// Either kind of rejection terminates this service.
    pub fn poll_write(&mut self, timeout: Duration) -> Result<Option<AsyncWrite>> {
        let outcome = self.poll_write_inner(timeout);
        if outcome.is_err() {
            self.faulted = true;
            let _ = self.deallocate();
        }
        outcome
    }
    fn poll_write_inner(&mut self, timeout: Duration) -> Result<Option<AsyncWrite>> {
        ensure!(!self.cancelled, "async service cancelled");
        ensure!(
            !self.closed && !self.faulted,
            "async service closed or faulted"
        );
        if Instant::now() >= self.deadline {
            let cleanup = self.deallocate();
            bail!("async receive deadline exceeded; cleanup={cleanup:?}")
        }
        self.epoch.check(self.fd.as_ref().unwrap())?;
        let wait = timeout.min(self.deadline.saturating_duration_since(Instant::now()));
        let raw = match transport::poll_event(self.fd.as_ref().unwrap(), wait) {
            Ok(Some(raw)) => raw,
            Ok(None) => {
                self.epoch.check(self.fd.as_ref().unwrap())?;
                if Instant::now() >= self.deadline {
                    let cleanup = self.deallocate();
                    bail!("async receive deadline exceeded; cleanup={cleanup:?}")
                }
                return Ok(None);
            }
            Err(e) => {
                self.faulted = true;
                let _ = self.deallocate();
                return Err(e);
            }
        };
        self.events.push(raw.clone());
        let parsed = match event::parse(&raw) {
            Ok(event) => event,
            Err(e) => {
                self.faulted = true;
                let _ = self.deallocate();
                return Err(e);
            }
        };
        self.epoch.observe(&parsed)?;
        let request = match parsed {
            Event::Request2(request) => request,
            other => {
                self.faulted = true;
                let _ = self.deallocate();
                bail!("unexpected async region event: {other:?}")
            }
        };
        let decision = classify(&self.binding, &request);
        let record = AsyncRequestRecord {
            raw_event: raw,
            request,
            accepted: decision.accepted,
            rejection: decision.reason.clone(),
            response: None,
        };
        self.records.push(record);
        let index = self.records.len() - 1;
        if let Some(rcode) = decision.rcode {
            // Cache generation is checked AGAIN immediately before replying. The
            // kernel handle also retains the request's original bus generation.
            self.epoch.check(self.fd.as_ref().unwrap())?;
            ensure!(
                Instant::now() < self.deadline,
                "async receive lifetime expired before response; no reply sent"
            );
            let mut response = prepare_response(&mut self.records[index], rcode)?;
            let outcome =
                transport::ioctl(self.fd.as_ref().unwrap(), abi::SEND_RESPONSE, &mut response);
            let response_record = self.records[index].response.as_mut().unwrap();
            match outcome {
                Ok(_) => response_record.completed = true,
                Err(e) => {
                    response_record.error = Some(format!("{e:#}"));
                    self.faulted = true;
                    let _ = self.deallocate();
                    return Err(e);
                }
            };
            self.epoch.check(self.fd.as_ref().unwrap())?;
        }
        if !decision.accepted {
            self.faulted = true;
            let _ = self.deallocate();
            bail!(
                "async request rejected: {}",
                decision.reason.unwrap_or_default()
            )
        }
        let record = &self.records[index];
        Ok(Some(AsyncWrite {
            raw_event: record.raw_event.clone(),
            request: record.request.clone(),
            response: record
                .response
                .clone()
                .context("accepted write missing response")?,
        }))
    }
    /// Only local address deallocation; no remote write. Closing the independent
    /// fd also releases any allocation or unresolved kernel request on errors.
    pub fn deallocate(&mut self) -> Result<()> {
        if self.closed {
            return Ok(());
        }
        let result = if self.allocated {
            if let Some(fd) = self.fd.as_ref() {
                let mut arg = abi::Handle {
                    handle: self.binding.handle,
                };
                transport::ioctl(fd, abi::DEALLOCATE, &mut arg).map(|_| ())
            } else {
                Ok(())
            }
        } else {
            Ok(())
        };
        self.allocated = false;
        self.closed = true;
        drop(self.fd.take());
        drop(self.control_lease.take());
        result
    }
    pub fn cancel(&mut self) -> Result<()> {
        self.cancelled = true;
        self.deallocate()
    }
    pub fn close(mut self) -> Result<()> {
        self.deallocate()
    }
}
impl Drop for AsyncRegion {
    fn drop(&mut self) {
        let _ = self.deallocate();
    }
}

struct Decision {
    accepted: bool,
    rcode: Option<u32>,
    reason: Option<String>,
}
fn classify(info: &AsyncRegionInfo, request: &Request2) -> Decision {
    let reject = |rcode, reason: &str| Decision {
        accepted: false,
        rcode: Some(rcode),
        reason: Some(reason.into()),
    };
    // Wrong-card generations cannot be interpreted as this camera's bus reset.
    if request.card == info.card && request.generation != info.generation {
        return Decision {
            accepted: false,
            rcode: None,
            reason: Some("stale or different request generation; no response sent".into()),
        };
    }
    // Gate by tcode BEFORE identity/address error replies: even a foreign or
    // misaddressed read/lock needs a nonzero ioctl response buffer. Leave its
    // handle pending and close instead of consuming it with an invalid zero size.
    if request.tcode != 0 && request.tcode != 1 {
        return Decision {
            accepted:false,rcode:None,
            reason:Some("unsupported non-write request; no explicit SEND_RESPONSE or TYPE_ERROR; close delegates pending-handle CONFLICT_ERROR cleanup to the kernel".into()),
        };
    }
    if request.closure != info.closure {
        return reject(7, "region closure mismatch");
    }
    if request.card != info.card
        || request.source_node_id != info.source_node_id
        || request.destination_node_id != info.destination_node_id
    {
        return reject(
            7,
            "request card/source/destination is not the pinned camera-to-host path",
        );
    }
    if request.length == 0
        || request.length > info.max_request_bytes
        || request.data.len() != request.length as usize
    {
        return reject(
            5,
            "write payload length is invalid or exceeds configured packet limit",
        );
    }
    if request.tcode == 0 && (request.length != 4 || request.offset % 4 != 0) {
        return reject(6, "quadlet write must contain one aligned quadlet");
    }
    let Some(end) = request.offset.checked_add(request.length as u64) else {
        return reject(7, "request address overflow");
    };
    if request.offset < info.offset || end > info.offset + info.length as u64 {
        return reject(7, "write lies outside the exact allocated region");
    }
    Decision {
        accepted: true,
        rcode: Some(0),
        reason: None,
    }
}
fn prepare_response(record: &mut AsyncRequestRecord, rcode: u32) -> Result<abi::SendResponse> {
    ensure!(
        record.response.is_none(),
        "response was already attempted for this request event; never retry"
    );
    ensure!(
        matches!(record.request.tcode, 0 | 1),
        "write-only SEND_RESPONSE: unsupported read/lock handle must remain pending until fd close"
    );
    record.response = Some(AsyncResponseRecord {
        handle: record.request.handle,
        rcode,
        length: 0,
        completed: false,
        error: None,
    });
    Ok(abi::SendResponse {
        rcode,
        length: 0,
        data: 0,
        handle: record.request.handle,
    })
}
#[cfg(test)]
mod tests {
    use super::*;
    fn info() -> AsyncRegionInfo {
        AsyncRegionInfo {
            offset: 0xffff_f0df_0000,
            length: 0xfffc,
            max_request_bytes: 0xfffc,
            handle: 10,
            closure: abi::ASYNC_REGION_CLOSURE,
            guid: 42,
            card: 1,
            generation: 9,
            source_node_id: 0xffc1,
            destination_node_id: 0xffc0,
        }
    }
    fn fake_service() -> AsyncRegion {
        let info = info();
        let state = event::BusState {
            node_id: info.source_node_id,
            local_node_id: info.destination_node_id,
            bm_node_id: info.destination_node_id,
            irm_node_id: info.destination_node_id,
            root_node_id: info.source_node_id,
            generation: info.generation,
        };
        AsyncRegion {
            fd: Some(CdevFd::from_file(File::open("/dev/null").unwrap())),
            control_lease: None,
            epoch: Epoch::new(state, info.card, info.guid),
            binding: info.clone(),
            info,
            records: Vec::new(),
            events: vec![vec![0xaa, 0xbb]],
            deadline: Instant::now() + Duration::from_secs(60),
            allocated: false,
            closed: false,
            faulted: false,
            cancelled: false,
        }
    }
    #[test]
    fn deadline_and_cancellation_close_service_without_losing_evidence() {
        let mut expired = fake_service();
        expired.deadline = Instant::now() - Duration::from_secs(1);
        assert!(expired
            .poll_write(Duration::ZERO)
            .unwrap_err()
            .to_string()
            .contains("deadline exceeded"));
        assert!(expired.closed && expired.fd.is_none());
        assert_eq!(expired.events, vec![vec![0xaa, 0xbb]]);
        let mut cancelled = fake_service();
        cancelled.cancel().unwrap();
        cancelled.cancel().unwrap();
        assert!(cancelled.cancelled && cancelled.closed && cancelled.fd.is_none());
        assert!(cancelled.poll_write(Duration::ZERO).is_err());
        assert_eq!(cancelled.events, vec![vec![0xaa, 0xbb]]);
    }
    #[test]
    fn deallocation_failure_still_closes_fd_and_is_not_retried() {
        let mut service = fake_service();
        service.allocated = true;
        assert!(service.deallocate().is_err());
        assert!(service.closed && !service.allocated && service.fd.is_none());
        service.deallocate().unwrap();
    }
    #[test]
    fn public_info_cannot_loosen_the_private_identity_binding() {
        let mut service = fake_service();
        let mut foreign = write();
        foreign.source_node_id += 1;
        service.info.source_node_id = foreign.source_node_id;
        service.info.offset = 0;
        service.info.length = u32::MAX;
        assert!(!classify(&service.binding, &foreign).accepted);
    }
    fn write() -> Request2 {
        let info = info();
        Request2 {
            closure: info.closure,
            tcode: 1,
            offset: info.offset,
            source_node_id: info.source_node_id,
            destination_node_id: info.destination_node_id,
            card: info.card,
            generation: info.generation,
            handle: 8,
            length: 4,
            data: vec![1, 2, 0xa5, 4],
        }
    }
    #[test]
    fn config_separates_region_capacity_from_packet_limit() {
        AsyncRegionConfig {
            offset: info().offset,
            length: 0xfffc,
            max_request_bytes: 512,
        }
        .validate()
        .unwrap();
        for config in [
            AsyncRegionConfig {
                offset: info().offset + 1,
                length: 4,
                max_request_bytes: 4,
            },
            AsyncRegionConfig {
                offset: (1u64 << 48) - 4,
                length: 8,
                max_request_bytes: 4,
            },
            AsyncRegionConfig {
                offset: 0,
                length: 4,
                max_request_bytes: 5,
            },
            AsyncRegionConfig {
                offset: 0,
                length: 0,
                max_request_bytes: 0,
            },
        ] {
            assert!(config.validate().is_err());
        }
    }
    #[test]
    fn accepted_camera_write_preserves_every_payload_byte() {
        let mut request = write();
        request.length = 0xfffc;
        request.data = (0..0xfffc).map(|i| (i % 251) as u8).collect();
        let decision = classify(&info(), &request);
        assert!(decision.accepted);
        assert_eq!(decision.rcode, Some(0));
        assert_eq!(request.data.len(), 65532);
        assert_ne!(request.data[65531], 0);
    }
    #[test]
    fn rejects_wrong_write_identity_without_declaring_reset() {
        let mut cases = Vec::new();
        let mut r = write();
        r.source_node_id += 1;
        cases.push((r, 7));
        let mut r = write();
        r.destination_node_id += 1;
        cases.push((r, 7));
        let mut r = write();
        r.card += 1;
        cases.push((r, 7));
        let mut r = write();
        r.closure += 1;
        cases.push((r, 7));
        for (request, rcode) in cases {
            let decision = classify(&info(), &request);
            assert!(!decision.accepted);
            assert_eq!(decision.rcode, Some(rcode));
        }
    }
    #[test]
    fn stale_generation_never_gets_even_an_error_response() {
        let mut r = write();
        r.generation -= 1;
        let d = classify(&info(), &r);
        assert!(!d.accepted);
        assert_eq!(d.rcode, None);
    }
    #[test]
    fn bounds_and_payload_disagreement_are_rejected() {
        let mut r = write();
        r.offset -= 1;
        assert_eq!(classify(&info(), &r).rcode, Some(7));
        let mut r = write();
        r.offset = info().offset + info().length as u64 - 3;
        assert_eq!(classify(&info(), &r).rcode, Some(7));
        let mut r = write();
        r.length = 8;
        assert_eq!(classify(&info(), &r).rcode, Some(5));
        let mut r = write();
        r.tcode = 0;
        r.offset += 1;
        assert_eq!(classify(&info(), &r).rcode, Some(6));
        let mut limits = info();
        limits.max_request_bytes = 3;
        assert_eq!(classify(&limits, &write()).rcode, Some(5));
    }
    #[test]
    fn response_is_marked_before_ioctl_and_cannot_be_retried() {
        let mut record = AsyncRequestRecord {
            raw_event: vec![1, 2, 3],
            request: write(),
            accepted: true,
            rejection: None,
            response: None,
        };
        let response = prepare_response(&mut record, 0).unwrap();
        assert_eq!(
            (
                response.handle,
                response.rcode,
                response.length,
                response.data
            ),
            (8, 0, 0, 0)
        );
        assert!(!record.response.as_ref().unwrap().completed);
        assert!(prepare_response(&mut record, 7).is_err());
        assert_eq!(record.response.as_ref().unwrap().rcode, 0);
    }
    // Model the ordering verified in stable Linux v6.1.141 core-cdev.c:809:
    // release_client_resource consumes handle BEFORE fw_get_response_length is
    // checked, regardless of rcode. close can release only still-pending handles.
    struct KernelPending {
        required_length: u32,
        pending: bool,
        explicit_calls: usize,
        wire_rcodes: Vec<u32>,
    }
    impl KernelPending {
        fn send_response(&mut self, response: &abi::SendResponse) -> Result<()> {
            ensure!(self.pending, "EINVAL: handle already consumed");
            self.pending = false;
            self.explicit_calls += 1;
            ensure!(
                response.length == self.required_length,
                "EINVAL: response length mismatch after consuming handle"
            );
            self.wire_rcodes.push(response.rcode);
            Ok(())
        }
        fn close(&mut self) {
            if self.pending {
                self.pending = false;
                self.wire_rcodes.push(4);
            }
        }
    }
    #[test]
    fn nonwrite_policy_preserves_handle_across_real_kernel_length_precheck() {
        // fw_get_response_length fixtures: read-quadlet=4, read-block=request
        // length, FETCH_ADD=operand length. No lock extcode calculator is added
        // to production; every lock is rejected without a SEND_RESPONSE ioctl.
        for (tcode, request_length, required_length) in [(4, 4, 4), (5, 512, 512), (0x13, 8, 8)] {
            let mut request = write();
            request.tcode = tcode;
            request.length = request_length;
            request.data = if tcode == 0x13 {
                vec![0x31; request_length as usize]
            } else {
                Vec::new()
            };
            let mut old = KernelPending {
                required_length,
                pending: true,
                explicit_calls: 0,
                wire_rcodes: Vec::new(),
            };
            let bad = abi::SendResponse {
                rcode: 6,
                length: 0,
                data: 0,
                handle: request.handle,
            };
            assert!(old.send_response(&bad).is_err());
            old.close();
            assert_eq!(old.explicit_calls, 1);
            assert!(old.wire_rcodes.is_empty());

            let decision = classify(&info(), &request);
            assert!(!decision.accepted);
            assert_eq!(decision.rcode, None);
            assert!(decision
                .reason
                .as_deref()
                .unwrap()
                .contains("CONFLICT_ERROR"));
            let mut record = AsyncRequestRecord {
                raw_event: vec![0xaa],
                request: request.clone(),
                accepted: false,
                rejection: decision.reason,
                response: None,
            };
            // Defense in depth also blocks a caller of the response constructor
            // before any attempt is recorded or a kernel handle is consumed.
            assert!(prepare_response(&mut record, 6).is_err());
            assert!(record.response.is_none());
            let mut fixed = KernelPending {
                required_length,
                pending: true,
                explicit_calls: 0,
                wire_rcodes: Vec::new(),
            };
            fixed.close();
            fixed.close();
            assert_eq!(fixed.explicit_calls, 0);
            assert_eq!(fixed.wire_rcodes, vec![4]);
            // Wrong source/closure must not take an earlier zero-length error
            // branch for the very same unsupported request.
            request.source_node_id += 1;
            request.closure += 1;
            assert_eq!(classify(&info(), &request).rcode, None);
        }
    }
    #[test]
    fn write_reply_still_satisfies_kernel_zero_length_precheck_once() {
        for tcode in [0, 1] {
            let mut request = write();
            request.tcode = tcode;
            let mut record = AsyncRequestRecord {
                raw_event: Vec::new(),
                request,
                accepted: true,
                rejection: None,
                response: None,
            };
            let response = prepare_response(&mut record, 0).unwrap();
            let mut kernel = KernelPending {
                required_length: 0,
                pending: true,
                explicit_calls: 0,
                wire_rcodes: Vec::new(),
            };
            kernel.send_response(&response).unwrap();
            kernel.close();
            assert_eq!(kernel.wire_rcodes, vec![0]);
            assert_eq!(kernel.explicit_calls, 1);
            assert!(prepare_response(&mut record, 0).is_err());
        }
    }
}
