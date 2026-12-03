//! Explicit, one-shot reproduction of the native Legacy remote-capture request.
//!
//! Native evidence: LegacyCaptureAgent::ShutterRelease posts an event; the
//! first-frame wait consumes it and writes field 0x783901fc with value 4.
//! This requests remote capture. It does not certify CCD activation or operate
//! an external mechanical shutter. Ordinary external-trigger capture never
//! creates this request. The caller must have completed normal BeginTransfer.

use crate::{device::Device, transport::Transport};
use anyhow::{ensure, Context, Result};
use serde::Serialize;

/// Intended command and transport acknowledgement, including ambiguous failures.
/// An acknowledgement establishes neither a valid exposure nor valid pixels.
#[derive(Debug, Clone, Serialize)]
pub struct RemoteCaptureAttempt {
    pub guid: String,
    pub serial: String,
    pub generation: u32,
    pub address: u64,
    pub command: u16,
    pub previous: u32,
    pub value: u32,
    pub write_acknowledged: bool,
    pub ccd_activation_verified: bool,
}

/// One command at most. This object is deliberately not Clone.
///
/// Construct a separate instance only for a separately requested diagnostic.
/// A failed write may already have reached the camera: this instance must never
/// retry it, and the command must not be saved in a register-restoration stack.
#[derive(Debug)]
pub struct RemoteCaptureRequest {
    guid: String,
    serial: String,
    generation: u32,
    command_address: u64,
    transfer_control_address: u64,
    attempt: Option<RemoteCaptureAttempt>,
}

impl RemoteCaptureRequest {
    /// Bind the implemented diagnostic to the currently discovered Legacy H25.
    /// Restriction to H25 is this implementation's tested scope, not a claim
    /// that the native command requires the HostCapture capability bit.
    pub fn for_h25(device: &Device) -> Result<Self> {
        device.require_supported()?;
        ensure!(device.provider == "phase-one-csr" && device.model_id == Some(0x50),
                "remote-capture diagnostic currently implements only H25");
        let capabilities = device.capabilities.as_ref().context("missing live H25 capabilities")?;
        ensure!(!capabilities.enhanced_mode,
                "Legacy remote-capture request cannot use an Enhanced session");
        let serial = device.serial.as_ref().context("remote capture requires a serial identity")?;
        ensure!(!serial.is_empty() && !device.guid.is_empty(), "missing remote-capture identity");
        Ok(Self {
            guid: device.guid.clone(),
            serial: serial.clone(),
            generation: device.generation,
            command_address: device.base("ISCSR")?.checked_add(0x1fc)
                .context("remote command address overflow")?,
            transfer_control_address: device.base("TSCSR")?.checked_add(8)
                .context("transfer control address overflow")?,
            attempt: None,
        })
    }

    /// True as soon as a command write is attempted, even without an ACK.
    pub fn attempted(&self) -> bool { self.attempt.is_some() }

    /// Retain this on errors: `write_acknowledged=false` is an ambiguous write,
    /// not proof that the camera did not receive the request.
    pub fn attempt_record(&self) -> Option<&RemoteCaptureAttempt> { self.attempt.as_ref() }

    /// Send once while the caller owns normal RX and has completed BeginTransfer.
    /// No post-command readback is performed because the command can self-clear.
    pub fn send<T: Transport>(&mut self, transport: &mut T) -> Result<RemoteCaptureAttempt> {
        ensure!(!self.attempted(), "remote capture already attempted; refusing to replay command 4");
        ensure!(transport.checked_generation()? == self.generation,
                "bus reset before remote-capture preflight");
        ensure!(transport.read(self.transfer_control_address)? == 1,
                "remote capture requires an armed normal transfer (TS08=1)");
        ensure!(transport.checked_generation()? == self.generation,
                "bus reset during remote-capture preflight");
        let previous = transport.read(self.command_address)?;
        ensure!(transport.checked_generation()? == self.generation,
                "bus reset before remote-capture command write");
        // Native 0x783901fc is a low16 field: preserve the rest of the quadlet.
        let value = (previous & 0xffff0000) | 4;
        self.attempt = Some(RemoteCaptureAttempt {
            guid: self.guid.clone(), serial: self.serial.clone(), generation: self.generation,
            address: self.command_address, command: 4, previous, value,
            write_acknowledged: false, ccd_activation_verified: false,
        });
        transport.write(self.command_address, value)?;
        let record = self.attempt.as_mut().expect("attempt recorded before write");
        record.write_acknowledged = true;
        Ok(record.clone())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{device::Capabilities, rom::Rom, transport::Packet};
    use anyhow::bail;
    use std::{cell::Cell, collections::BTreeMap};

    const IS: u64 = 0xfffff0002000;
    const TS: u64 = 0xfffff0001000;
    const GENERATION: u32 = 41;

    struct Mock {
        generation: Cell<u32>,
        words: BTreeMap<u64, u32>,
        reads: Vec<u64>,
        writes: Vec<(u64, u32)>,
        reset_on_read: Option<u64>,
        fail_read: Option<u64>,
        fail_write_after_delivery: bool,
        generation_error: bool,
    }
    impl Mock {
        fn new() -> Self {
            Self {
                generation: Cell::new(GENERATION),
                words: BTreeMap::from([(TS+8,1), (IS+0x1fc,0xabcd0005)]),
                reads: vec![], writes: vec![], reset_on_read: None, fail_read: None,
                fail_write_after_delivery: false, generation_error: false,
            }
        }
        fn device(&self) -> Device {
            let mut device = Device::identify("mock/h25",
                Rom::from_wire(include!("../fixtures/h25-cc001193-rom.rs")).unwrap(),
                GENERATION).unwrap();
            device.supported = true;
            device.capabilities = Some(Capabilities {
                cap44: 0x1b82b6ff, cap48: 1, transfer: 0x02001000,
                raw_width: 4134, raw_height: 5488, pixel_format: 0x4000,
                base_iso: 50, gain_word: 0, enhanced_mode: false,
                emcsr_compatibility_mapping: false,
            });
            device
        }
    }
    impl Transport for Mock {
        fn rom(&mut self) -> Result<Vec<u32>> { bail!("unexpected ROM read in command path") }
        fn read(&mut self, address: u64) -> Result<u32> {
            self.reads.push(address);
            if self.fail_read == Some(address) { bail!("injected read failure"); }
            let value = *self.words.get(&address).context("unexpected register read")?;
            if self.reset_on_read == Some(address) { self.generation.set(GENERATION + 1); }
            Ok(value)
        }
        fn write(&mut self, address: u64, value: u32) -> Result<()> {
            self.writes.push((address, value));
            self.words.insert(address, value);
            if self.fail_write_after_delivery { bail!("lost ACK after command delivery"); }
            Ok(())
        }
        fn generation(&self) -> u32 { self.generation.get() }
        fn checked_generation(&self) -> Result<u32> {
            if self.generation_error { bail!("GET_INFO failed"); }
            Ok(self.generation())
        }
        fn rx_start(&mut self, _:u32, _:u32, _:u32)->Result<u32>{bail!("unexpected RX start")}
        fn rx_next(&mut self, _:usize, _:u32)->Result<Option<Packet>>{bail!("unexpected RX read")}
        fn rx_stop(&mut self)->Result<()>{bail!("unexpected RX stop")}
    }

    #[test]
    fn native_low16_command_preserves_high_bits_and_is_never_replayed() {
        let mut transport = Mock::new();
        let mut request = RemoteCaptureRequest::for_h25(&transport.device()).unwrap();
        let record = request.send(&mut transport).unwrap();
        assert_eq!(transport.reads, [TS+8, IS+0x1fc]); // no command readback
        assert_eq!(transport.writes, [(IS+0x1fc,0xabcd0004)]);
        assert_eq!((record.previous, record.value, record.command), (0xabcd0005,0xabcd0004,4));
        assert!(record.write_acknowledged && !record.ccd_activation_verified);
        assert!(request.send(&mut transport).is_err());
        drop(request); // dropping must not restore command5 or issue another command
        assert_eq!(transport.writes.len(),1);
    }

    #[test]
    fn an_ack_failure_after_delivery_is_latched_before_returning_error() {
        let mut transport = Mock::new();
        transport.fail_write_after_delivery = true;
        let mut request = RemoteCaptureRequest::for_h25(&transport.device()).unwrap();
        assert!(request.send(&mut transport).is_err());
        assert!(request.attempted());
        assert!(!request.attempt_record().unwrap().write_acknowledged);
        assert_eq!(transport.words[&(IS+0x1fc)],0xabcd0004); // camera saw it
        transport.fail_write_after_delivery = false;
        assert!(request.send(&mut transport).is_err());
        assert_eq!(transport.writes.len(),1);
    }

    #[test]
    fn reset_at_each_preflight_boundary_prevents_any_command() {
        for reset in [None, Some(TS+8), Some(IS+0x1fc)] {
            let mut transport = Mock::new();
            let mut request = RemoteCaptureRequest::for_h25(&transport.device()).unwrap();
            if reset.is_none() { transport.generation.set(GENERATION + 1); }
            transport.reset_on_read = reset;
            assert!(request.send(&mut transport).is_err());
            assert!(!request.attempted());
            assert!(transport.writes.is_empty());
        }
    }

    #[test]
    fn inactive_dark_and_host_capture_controls_are_rejected_without_writes() {
        for control in [0, 0x8001, 0x10001, 0xffffffff] {
            let mut transport = Mock::new();
            transport.words.insert(TS+8,control);
            let mut request = RemoteCaptureRequest::for_h25(&transport.device()).unwrap();
            assert!(request.send(&mut transport).is_err());
            assert_eq!(transport.reads,[TS+8]);
            assert!(transport.writes.is_empty());
        }
    }

    #[test]
    fn read_and_topology_failures_do_not_request_capture() {
        for register in [TS+8,IS+0x1fc] {
            let mut transport = Mock::new();
            transport.fail_read = Some(register);
            let mut request = RemoteCaptureRequest::for_h25(&transport.device()).unwrap();
            assert!(request.send(&mut transport).is_err());
            assert!(!request.attempted() && transport.writes.is_empty());
        }
        let mut transport = Mock::new();
        transport.generation_error = true;
        let mut request = RemoteCaptureRequest::for_h25(&transport.device()).unwrap();
        assert!(request.send(&mut transport).is_err());
        assert!(transport.reads.is_empty() && transport.writes.is_empty());
    }

    #[test]
    fn identity_scope_is_legacy_h25_but_does_not_require_host_capture_bit() {
        let transport = Mock::new();
        let device = transport.device();
        let mut no_host_capture = device.clone();
        no_host_capture.capabilities.as_mut().unwrap().cap44 &= !(1 << 28);
        assert!(RemoteCaptureRequest::for_h25(&no_host_capture).is_ok());
        for case in 0..6 {
            let mut d = device.clone();
            match case {
                0 => d.model_id = Some(0x42),
                1 => d.provider = "leaf".into(),
                2 => d.supported = false,
                3 => d.capabilities.as_mut().unwrap().enhanced_mode = true,
                4 => d.serial = None,
                _ => { d.csr_bases.remove("ISCSR"); },
            }
            assert!(RemoteCaptureRequest::for_h25(&d).is_err());
        }
    }
}
