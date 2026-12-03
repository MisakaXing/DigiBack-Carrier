use anyhow::{bail, Result};
use phaseone::{
    capture,
    device::{self, Device},
    rom::Rom,
    transport::{Packet, PacketMeta, Transport},
};
use std::{
    collections::BTreeMap,
    path::PathBuf,
    sync::atomic::{AtomicUsize, Ordering},
    time::Duration,
};
const CS: u64 = 0xfffff0016200;
const IS: u64 = 0xfffff0015f00;
const TS: u64 = 0xfffff0015e00;
struct Mock {
    registers: BTreeMap<u64, u32>,
    original: BTreeMap<u64, u32>,
    generation: u32,
    writes: Vec<(u64, u32)>,
    write_epochs: Vec<(u32, u64, u32)>,
    actions: Vec<&'static str>,
    remaining: usize,
    slot: u32,
    fail_next: bool,
    reset_next: bool,
    fail_start: bool,
    bad_gain_readback: bool,
    fail_after_slot: Option<u32>,
    image_counter: u32,
    suppress_counter: bool,
    bad_prefix: bool,
    disabled_at: Option<std::time::Instant>,
    rx_stopped_at: Option<std::time::Instant>,
    raw_path_to_check: Option<PathBuf>,
    raw_existed_at_rx_stop: bool,
    enabled_at: Vec<std::time::Instant>,
    diagnostic_read_failure: bool,
    local_topology_error: bool,
    idle_receive_polls: usize,
}
impl Mock {
    fn new() -> Self {
        let registers = BTreeMap::from([
            (CS + 0x44, 0x00163bbf),
            (CS + 0x48, 0),
            (CS + 0x6c, 0x01000800),
            (CS + 4, 3120),
            (CS + 8, 2060),
            (CS + 0x38, 0x4000),
            (CS + 0x30, 50),
            (IS + 0x12c, 0xabcd0000),
            (TS, 0xdead0000),
            (TS + 4, 0xff),
            (TS + 8, 0),
            (IS + 0x104, 0xbeef0001),
            (IS + 0x108, 7),
            (IS + 0x10c, 8),
            (IS + 0x110, 9),
            (IS + 0x114, 10),
            (IS + 0x200, 0x12345678),
        ]);
        Self {
            original: registers.clone(),
            registers,
            generation: 7,
            writes: Vec::new(),
            write_epochs: Vec::new(),
            actions: Vec::new(),
            remaining: 3120 * 2060 * 2,
            slot: 0,
            fail_next: false,
            reset_next: false,
            fail_start: false,
            bad_gain_readback: false,
            fail_after_slot: None,
            image_counter: 0,
            suppress_counter: false,
            bad_prefix: false,
            disabled_at: None,
            rx_stopped_at: None,
            raw_path_to_check: None,
            raw_existed_at_rx_stop: false,
            enabled_at: Vec::new(),
            diagnostic_read_failure: false,
            local_topology_error: false,
            idle_receive_polls: 0,
        }
    }
    fn device(&mut self) -> Device {
        Device::discover(self, "mock/fw0").unwrap()
    }
}
impl Transport for Mock {
    fn rom(&mut self) -> Result<Vec<u32>> {
        Ok(Rom::from_wire(include!("../fixtures/bb010542-rom.rs"))?.words)
    }
    fn read(&mut self, a: u64) -> Result<u32> {
        if a == CS + 0x60 && self.diagnostic_read_failure && !self.enabled_at.is_empty() {
            self.diagnostic_read_failure = false;
            bail!("injected transient diagnostic NO_ACK");
        }
        let value = *self.registers.get(&a).unwrap_or(if a == CS + 0x60 {
            &self.image_counter
        } else {
            &0
        });
        if a == IS + 0x12c && self.bad_gain_readback && !self.writes.is_empty() {
            self.bad_gain_readback = false;
            return Ok(value ^ 1);
        }
        Ok(value)
    }
    fn write(&mut self, a: u64, v: u32) -> Result<()> {
        self.writes.push((a, v));
        self.write_epochs.push((self.image_counter, a, v));
        if a == TS + 8 && v == 1 {
            self.enabled_at.push(std::time::Instant::now());
            self.actions.push("camera_enable")
        }
        if a == TS + 8 && v == 0 {
            self.disabled_at=Some(std::time::Instant::now());
            self.actions.push("camera_disable")
        }
        self.registers.insert(a, v);
        Ok(())
    }
    fn generation(&self) -> u32 {
        self.generation
    }
    fn checked_generation(&self) -> Result<u32> {
        if self.local_topology_error && self.slot > 0 { bail!("FW_CDEV_IOC_GET_INFO local generation: injected EIO"); }
        Ok(self.generation)
    }
    fn rx_start(&mut self, _: u32, _: u32, _: u32) -> Result<u32> {
        self.actions.push("rx_start");
        self.slot = 0;
        self.remaining = 3120 * 2060 * 2;
        if self.fail_start {
            bail!("injected RX start failure")
        }
        Ok(3)
    }
    fn rx_next(&mut self, capacity: usize, _: u32) -> Result<Option<Packet>> {
        if self.idle_receive_polls > 0 {
            self.idle_receive_polls -= 1;
            std::thread::sleep(Duration::from_millis(100));
            return Ok(None);
        }
        if self.fail_next || self.fail_after_slot == Some(self.slot) {
            bail!("injected receive failure")
        }
        if self.reset_next {
            self.generation += 1;
        }
        let n = self.remaining.min(capacity);
        if n == 0 {
            bail!("exhausted")
        };
        let mut payload = vec![0u8; n];
        if self.slot == 0 && !self.bad_prefix {
            payload[..6].copy_from_slice(&[0xfe, 0xfe, 0x14, 0x18, 0x17, 0xdc]);
        }
        let meta = PacketMeta {
            length: n as u32,
            generation: self.generation,
            slot: self.slot,
            ..Default::default()
        };
        self.slot += 1;
        self.remaining -= n;
        if self.remaining == 0 && !self.suppress_counter {
            self.image_counter += 1;
        }
        Ok(Some(Packet { meta, payload }))
    }
    fn rx_stop(&mut self) -> Result<()> {
        self.raw_existed_at_rx_stop = self.raw_path_to_check.as_ref().is_some_and(|p|p.exists());
        self.rx_stopped_at=Some(std::time::Instant::now());
        self.actions.push("rx_stop");
        Ok(())
    }
}
struct Temp(PathBuf);
impl Temp {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let path = std::env::temp_dir().join(format!(
            "phaseone-test-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::SeqCst)
        ));
        std::fs::create_dir(&path).unwrap();
        Self(path)
    }
}
impl Drop for Temp {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}
#[test]
fn iso_changes_real_gain_preserves_high_bits_and_rolls_back_failed_readback() {
    let mut t = Mock::new();
    let d = t.device();
    assert!(d.supported);
    assert_eq!(device::set_iso(&mut t, &d, 100).unwrap(), 0xabcd0001);
    assert_eq!(device::set_iso(&mut t, &d, 50).unwrap(), 0xabcd0000);
    let before = t.registers[&(IS + 0x12c)];
    t.writes.clear();
    t.bad_gain_readback = true;
    assert!(device::set_iso(&mut t, &d, 100).is_err());
    assert_eq!(t.registers[&(IS + 0x12c)], before);
}

#[test]
fn status_preserves_words_and_records_submillisecond_exposure() {
    let mut t = Mock::new();
    t.registers.insert(CS + 0x20, 0xabcd0007);
    t.registers.insert(IS + 0x0c, 0xdead0003);
    t.registers.insert(CS + 0x60, 17000);
    let d = t.device();
    let s = device::status(&mut t, &d).unwrap();
    assert_eq!(s["exposure_microseconds"], 21);
    assert_eq!(s["registers"]["integration_ticks"], 0xdead0003u32);
    assert_eq!(s["registers"]["image_counter"], 17000);
    assert!(t.writes.is_empty());
    t.registers.insert(CS + 0x20, 0);
    assert!(device::status(&mut t, &d).unwrap()["exposure_microseconds"].is_null());
    t.generation += 1;
    assert!(device::status(&mut t, &d).is_err());
}
#[test]
fn unknown_capability_profile_never_writes() {
    let mut t = Mock::new();
    t.registers.insert(CS + 0x44, 0x00163bbf | (1 << 14));
    let d = t.device();
    assert!(!d.supported);
    assert!(device::set_iso(&mut t, &d, 50).is_err());
    assert!(t.writes.is_empty());
}
#[test]
fn emcsr_fallback_is_gated_by_bit7_independently_of_enhanced_bit8() {
    let mut t = Mock::new();
    t.registers.insert(CS + 0x48, 1 << 7);
    let d = t.device();
    assert_eq!(d.csr_bases["EMCSR"], TS + 0x100);
    assert!(!d.capabilities.unwrap().enhanced_mode);
}
#[test]
fn successful_frame_orders_rx_before_enable_restores_and_keeps_exact_pixels() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let mut events = Vec::new();
    let result = capture::capture(&mut t, &d, 100, &temp.0, Duration::from_secs(5), |e| {
        events.push(e)
    })
    .unwrap();
    assert_eq!(result["event"], "complete");
    assert_eq!(events[0]["event"], "armed");
    assert_eq!(
        t.actions,
        ["rx_start", "camera_enable", "camera_disable", "rx_stop"]
    );
    assert_eq!(t.registers, t.original);
    let sensor = std::fs::read(temp.0.join("sensor-u16le.bin")).unwrap();
    assert_eq!(sensor.len(), 12_854_400);
    assert_eq!(&sensor[..6], &[0xfe, 0xfe, 0x18, 0x14, 0xdc, 0x17]);
    let meta: serde_json::Value =
        serde_json::from_slice(&std::fs::read(temp.0.join("meta.json")).unwrap()).unwrap();
    assert_eq!(meta["crop"], serde_json::json!([22, 6, 3072, 2047]));
    assert_eq!(meta["color_matrix"].as_array().unwrap().len(), 9);
    assert_eq!(meta["sensor_sha256"].as_str().unwrap().len(), 64);
}

#[test]
fn other_serial_never_reuses_bb010542_color_matrix() {
    let mut t = Mock::new();
    let mut d = t.device();
    d.serial = Some("BB999999".into());
    let temp = Temp::new();
    capture::capture(&mut t, &d, 50, &temp.0, Duration::from_secs(5), |_| {}).unwrap();
    let meta: serde_json::Value =
        serde_json::from_slice(&std::fs::read(temp.0.join("meta.json")).unwrap()).unwrap();
    assert!(meta["color_matrix"].is_null());
    assert_eq!(meta["calibration_status"], "not-requested");
    assert_eq!(meta["raw_black_domain"], "sensor-native-unsubtracted");
    assert_eq!(meta["factory_static_corrected"], false);
    assert_eq!(meta["factory_black_corrected"], false);
    assert_eq!(meta["calibration_available"], false);
    assert_eq!(t.registers, t.original);
}
#[test]
fn receive_failure_restores_all_registers_and_withholds_raw() {
    let mut t = Mock::new();
    let d = t.device();
    t.fail_next = true;
    let temp = Temp::new();
    assert!(capture::capture(&mut t, &d, 100, &temp.0, Duration::from_secs(1), |_| {}).is_err());
    assert_eq!(t.registers, t.original);
    assert!(!temp.0.join("sensor-u16le.bin").exists());
    let report = std::fs::read_to_string(temp.0.join("capture.json")).unwrap();
    assert!(report.contains("injected receive failure"));
    assert!(report.contains("\"cleanup_ok\": true"));
    assert!(std::fs::read_to_string(temp.0.join("restore.jsonl"))
        .unwrap()
        .contains("restore_host_rx_stop"));
}
#[test]
fn rx_start_failure_still_stops_and_restores() {
    let mut t = Mock::new();
    let d = t.device();
    t.fail_start = true;
    let temp = Temp::new();
    assert!(capture::capture(&mut t, &d, 100, &temp.0, Duration::from_secs(1), |_| {}).is_err());
    assert_eq!(t.registers, t.original);
    assert_eq!(t.actions, ["rx_start", "rx_stop"]);
}
#[test]
fn reset_aborts_frame_and_skips_stale_register_writes() {
    let mut t = Mock::new();
    let d = t.device();
    t.reset_next = true;
    let temp = Temp::new();
    assert!(capture::capture(&mut t, &d, 100, &temp.0, Duration::from_secs(1), |_| {}).is_err());
    assert_eq!(t.actions, ["rx_start", "camera_enable", "rx_stop"]);
    assert!(!temp.0.join("sensor-u16le.bin").exists());
    assert_eq!(
        std::fs::metadata(temp.0.join("iso-full.bin"))
            .unwrap()
            .len(),
        2048
    );
    assert!(std::fs::read_to_string(temp.0.join("restore.jsonl"))
        .unwrap()
        .contains("bus reset"));
}
#[test]
fn unwind_triggers_raii_restore() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let _ = capture::capture(&mut t, &d, 100, &temp.0, Duration::from_secs(1), |_| {
            panic!("UI callback panicked")
        });
    }));
    assert!(r.is_err());
    assert_eq!(t.registers, t.original);
    assert_eq!(t.actions.last(), Some(&"rx_stop"));
}
#[test]
fn refuses_existing_capture_without_camera_mutation() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    std::fs::write(temp.0.join("capture.json"), b"existing").unwrap();
    assert!(capture::capture(&mut t, &d, 50, &temp.0, Duration::from_secs(1), |_| {}).is_err());
    assert!(t.writes.is_empty());
    assert_eq!(
        std::fs::read(temp.0.join("capture.json")).unwrap(),
        b"existing"
    );
}

#[test]
fn continuous_two_frames_automatically_rearm_and_restore_each_transfer() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let mut events = Vec::new();
    let result = capture::listen_with_rearm_delay(&mut t, &d, 100, &temp.0, Duration::from_secs(5), 2, Duration::ZERO, |e| {
        events.push(e)
    })
    .unwrap();
    assert_eq!(result["frames"], 2);
    assert_eq!(result["reason"], "frame_limit");
    assert_eq!(result["cleanup_ok"], true);
    assert_eq!(
        t.actions,
        [
            "rx_start",
            "camera_enable",
            "camera_disable",
            "rx_stop",
            "rx_start",
            "camera_enable",
            "camera_disable",
            "rx_stop"
        ]
    );
    assert_eq!(t.registers, t.original);
    assert_eq!(events.iter().filter(|e| e["event"] == "armed").count(), 2);
    assert_eq!(
        events
            .iter()
            .filter(|e| e["event"] == "frame_complete")
            .count(),
        2
    );
    for number in [1, 2] {
        let path = temp.0.join(format!("frame-{number:06}"));
        assert_eq!(
            std::fs::metadata(path.join("sensor-u16le.bin"))
                .unwrap()
                .len(),
            12854400
        );
        let meta: serde_json::Value =
            serde_json::from_slice(&std::fs::read(path.join("meta.json")).unwrap()).unwrap();
        assert_eq!(meta["camera_status"]["registers"]["ts_enable"], 1);
        assert_eq!(meta["continuous_sequence"], number);
    }
    let packets = std::fs::read_to_string(temp.0.join("frame-000002/packets.jsonl")).unwrap();
    let first: serde_json::Value = serde_json::from_str(packets.lines().next().unwrap()).unwrap();
    assert_eq!(first["meta"]["slot"], 0);
}
#[test]
fn continuous_receive_failure_restores_and_reports_session_error() {
    let mut t = Mock::new();
    let d = t.device();
    t.fail_next = true;
    let temp = Temp::new();
    assert!(capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0, Duration::from_secs(5), 0, Duration::ZERO, |_| {}).is_err());
    assert_eq!(t.registers, t.original);
    let r: serde_json::Value =
        serde_json::from_slice(&std::fs::read(temp.0.join("session.json")).unwrap()).unwrap();
    assert_eq!(r["frames"], 0);
    assert_eq!(r["cleanup_ok"], true);
    assert!(!temp.0.join("frame-000001/sensor-u16le.bin").exists());
}

#[test]
fn continuous_partial_failure_preserves_evidence_and_never_saves_shifted_raw() {
    let mut t = Mock::new();
    let d = t.device();
    t.fail_after_slot = Some(1);
    let temp = Temp::new();
    assert!(capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0, Duration::from_secs(5), 0, Duration::ZERO, |_| {}).is_err());
    assert_eq!(t.registers, t.original);
    let path = temp.0.join("frame-000001");
    assert!(!path.join("sensor-u16le.bin").exists());
    assert_eq!(
        std::fs::metadata(path.join("iso-full.bin")).unwrap().len(),
        2048
    );
    let r: serde_json::Value =
        serde_json::from_slice(&std::fs::read(path.join("capture.json")).unwrap()).unwrap();
    assert_eq!(r["complete"], false);
    assert_eq!(r["accepted_packets"], 1);
}
#[test]
fn continuous_reset_never_restores_registers_across_generation() {
    let mut t = Mock::new();
    let d = t.device();
    t.reset_next = true;
    let temp = Temp::new();
    let error=capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0, Duration::from_secs(5), 0, Duration::ZERO, |_| {}).unwrap_err();
    let message=format!("{error:#}");
    assert!(message.to_lowercase().contains("bus reset"),"Primary failure must be retained: {message}");
    assert!(message.contains("cleanup incomplete"));
    assert_eq!(t.actions, ["rx_start", "camera_enable", "rx_stop"]);
    let r: serde_json::Value =
        serde_json::from_slice(&std::fs::read(temp.0.join("session.json")).unwrap()).unwrap();
    assert_eq!(r["cleanup_ok"], false);
    assert_eq!(r["frames"], 0);
    assert!(!temp.0.join("frame-000001/sensor-u16le.bin").exists());
}

#[test]
fn resident_rejects_same_exposure_counter_and_restores() {
    let mut t = Mock::new();
    let d = t.device();
    t.suppress_counter = true;
    let temp = Temp::new();
    assert!(capture::listen_with_rearm_delay(&mut t, &d, 100, &temp.0, Duration::from_secs(5), 1, Duration::ZERO, |_| {}).is_err());
    assert!(!temp.0.join("frame-000001/sensor-u16le.bin").exists());
    assert_eq!(t.registers, t.original);
    let r = std::fs::read_to_string(temp.0.join("frame-000001/capture.json")).unwrap();
    assert!(r.contains("exposure counter"));
}
#[test]
fn resident_rejects_wrong_known_bb01_prefix_and_restores() {
    let mut t = Mock::new();
    let d = t.device();
    t.bad_prefix = true;
    let temp = Temp::new();
    assert!(capture::listen_with_rearm_delay(&mut t, &d, 100, &temp.0, Duration::from_secs(5), 1, Duration::ZERO, |_| {}).is_err());
    assert!(!temp.0.join("frame-000001/sensor-u16le.bin").exists());
    assert_eq!(t.registers, t.original);
}

#[test]
fn disabled_camera_settles_before_host_receive_resources_are_stopped() {
    let mut t=Mock::new();
    let d=t.device();
    t.fail_next=true;
    let temp=Temp::new();
    assert!(capture::capture(&mut t,&d,50,&temp.0,Duration::from_secs(1),|_|{}).is_err());
    let elapsed=t.rx_stopped_at.unwrap().duration_since(t.disabled_at.unwrap());
    assert!(elapsed>=Duration::from_millis(100),"Firmware disable settle skipped: {elapsed:?}");
    assert_eq!(t.registers,t.original);
}

#[test]
fn continuous_frames_keep_sensor_settings_until_listener_exits() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    capture::listen_with_rearm_delay(&mut t, &d, 100, &temp.0, Duration::from_secs(5), 2, Duration::ZERO, |_| {}).unwrap();
    // The old per-frame cleanup/reconfigure path wrote these at counter 1.
    // A mechanical second exposure may already be integrating at that point.
    for address in [IS + 0x108, IS + 0x10c, IS + 0x110, IS + 0x114, IS + 0x200] {
        let epochs: Vec<_> = t.write_epochs.iter().filter(|(_, a, _)| *a == address).map(|(counter, _, _)| *counter).collect();
        assert_eq!(epochs, vec![0, 2], "image register 0x{address:x} rewritten between exposures");
    }
    // Preserve the native initialization write, including high bits. It must
    // not be repeated merely because another exposure is expected.
    let mode_epochs: Vec<_> = t.write_epochs.iter().filter(|(_, a, _)| *a == IS + 0x104).map(|(counter, _, _)| *counter).collect();
    assert_eq!(mode_epochs, vec![0, 2]);
    // Native per-frame gain is intentionally rewritten even at unchanged ISO.
    let gain_epochs: Vec<_> = t.write_epochs.iter().filter(|(_, a, _)| *a == IS + 0x12c)
        .map(|(counter, _, _)| *counter).collect();
    assert_eq!(gain_epochs, vec![0, 1, 2]);
    assert_eq!(t.registers, t.original);
    let second = std::fs::read_to_string(temp.0.join("frame-000002/restore.jsonl")).unwrap();
    assert!(!second.contains("0xfffff0016100"));
    let restored = std::fs::read_to_string(temp.0.join("session-restore.jsonl")).unwrap();
    assert!(restored.contains("0xfffff0016100"));
}

#[test]
fn stop_camera_and_receiver_before_materializing_raw_on_storage() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let raw = temp.0.join("sensor-u16le.bin");
    t.raw_path_to_check = Some(raw.clone());
    capture::capture(&mut t, &d, 50, &temp.0, Duration::from_secs(5), |_| {}).unwrap();
    assert!(!t.raw_existed_at_rx_stop, "RAW was saved while camera transport was still enabled");
    assert!(raw.exists());
    assert_eq!(t.registers, t.original);
}

#[test]
fn rearm_delay_holds_transfer_off_and_notifies_ui_before_second_enable() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let delay = Duration::from_millis(160);
    let mut completed_at = Vec::new();
    let mut countdowns = Vec::new();
    let result = capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0,
        Duration::from_secs(5), 2, delay, |event| {
            if event["event"] == "frame_complete" {
                assert_eq!(event["receiver_still_armed"], false);
                completed_at.push(std::time::Instant::now());
            }
            if event["event"] == "rearm_delay" {
                assert_eq!(event["receiver_still_armed"], false);
                countdowns.push(event);
            }
        }).unwrap();
    assert_eq!(t.enabled_at.len(), 2);
    assert!(t.enabled_at[1].duration_since(completed_at[0]) >= delay);
    assert_eq!(countdowns.len(), 2, "initial and between-frame delays, none after the final frame");
    assert_eq!(countdowns[0]["initial_arm"], true);
    assert_eq!(countdowns[1]["next_sequence"], 2);
    assert_eq!(result["rearm_delay_ms"], 160);
    assert_eq!(t.registers, t.original);
    let log = std::fs::read_to_string(temp.0.join("session-restore.jsonl")).unwrap();
    assert!(log.contains("rearm_delay_started"));
    assert!(log.contains("rearm_delay_finished"));
}

#[test]
fn rearm_delay_rejects_invalid_interval_before_camera_writes() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let result = capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0,
        Duration::from_secs(5), 2, Duration::from_secs(61), |_| {});
    assert!(result.is_err());
    assert!(t.writes.is_empty());
    assert!(t.enabled_at.is_empty());
}

#[test]
fn cancellation_during_rearm_delay_does_not_enable_next_frame() {
    // Isolate the process-global signal flag from the parallel lifecycle tests.
    const CHILD: &str = "PHASEONE_TEST_CANCEL_REARM_CHILD";
    if std::env::var_os(CHILD).is_none() {
        let status = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "cancellation_during_rearm_delay_does_not_enable_next_frame", "--nocapture"])
            .env(CHILD, "1").status().unwrap();
        assert!(status.success());
        return;
    }
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let mut cooldown_started = None;
    let result = capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0,
        Duration::from_secs(5), 0, Duration::from_secs(5), |event| {
            if event["event"] == "rearm_delay" && event["after_sequence"] == 1 {
                cooldown_started = Some(std::time::Instant::now());
                capture::CANCELLED.store(true, Ordering::Relaxed);
            }
        }).unwrap();
    assert!(cooldown_started.unwrap().elapsed() < Duration::from_secs(1), "Cancellation waited for full cooldown");
    assert_eq!(result["reason"], "cancelled");
    assert_eq!(result["frames"], 1);
    assert_eq!(t.enabled_at.len(), 1);
    assert_eq!(t.registers, t.original);
}

#[test]
fn initial_arm_delay_precedes_sensor_writes_and_host_receiver_start() {
    let mut t = Mock::new();
    let d = t.device();
    let temp = Temp::new();
    let delay = Duration::from_millis(160);
    let start = std::time::Instant::now();
    let mut initial_events = 0;
    capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0,
        Duration::from_secs(5), 1, delay, |e| {
            if e["event"] == "rearm_delay" { initial_events += 1; assert_eq!(e["initial_arm"], true); }
        }).unwrap();
    assert_eq!(initial_events, 1);
    assert!(t.enabled_at[0].duration_since(start) >= delay);
    let log = std::fs::read_to_string(temp.0.join("session-restore.jsonl")).unwrap();
    assert!(log.find("rearm_delay_finished").unwrap() < log.find("write_verified").unwrap());
    assert_eq!(t.registers, t.original);
}

#[test]
fn cancellation_in_initial_arm_delay_leaves_sensor_and_receiver_untouched() {
    const CHILD: &str = "PHASEONE_TEST_CANCEL_INITIAL_ARM_CHILD";
    if std::env::var_os(CHILD).is_none() {
        let status = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "cancellation_in_initial_arm_delay_leaves_sensor_and_receiver_untouched"])
            .env(CHILD, "1").status().unwrap();
        assert!(status.success()); return;
    }
    let mut t = Mock::new(); let d = t.device(); let temp = Temp::new();
    let start = std::time::Instant::now();
    let result = capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0,
        Duration::from_secs(5), 0, Duration::from_secs(5), |e| {
            if e["event"] == "rearm_delay" { capture::CANCELLED.store(true, Ordering::Relaxed); }
        }).unwrap();
    assert!(start.elapsed() < Duration::from_secs(1));
    assert_eq!(result["frames"], 0); assert_eq!(result["reason"], "cancelled");
    assert!(t.writes.is_empty()); assert!(t.actions.is_empty());
}

#[test]
fn transient_diagnostic_read_failure_keeps_iso_receiver_running_to_complete_frame() {
    const CHILD: &str = "PHASEONE_TEST_DIAGNOSTIC_FAILURE_CHILD";
    if std::env::var_os(CHILD).is_none() {
        let status = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "transient_diagnostic_read_failure_keeps_iso_receiver_running_to_complete_frame"])
            .env(CHILD, "1").env("PHASEONE_CAPTURE_TRACE_SIGNALS", "1").status().unwrap();
        assert!(status.success()); return;
    }
    let mut t = Mock::new(); let d = t.device(); let temp = Temp::new();
    t.diagnostic_read_failure = true; t.idle_receive_polls = 6;
    let reset = std::env::var_os("PHASEONE_TEST_DIAGNOSTIC_RESET").is_some();
    t.reset_next = reset;
    let mut diagnostic_error = false;
    let result = capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0,
        Duration::from_secs(5), 1, Duration::ZERO, |e| {
            if e["event"] == "waiting_signal_diagnostic_disabled" {
                diagnostic_error = true; assert_eq!(e["host_receiver_kept_running"], true);
            }
        });
    assert!(diagnostic_error);
    if reset {
        assert!(result.is_err(), "Real generation change must still abort capture");
        assert!(!temp.0.join("frame-000001/sensor-u16le.bin").exists());
        assert_eq!(t.writes.iter().filter(|&&(a,v)|a==TS+8&&v==0).count(),0,"Never restore a stale node after a real reset");
        return;
    }
    let result = result.unwrap();
    assert_eq!(result["frames"], 1);
    assert_eq!(result["cleanup_ok"], true);
    assert_eq!(t.actions.iter().filter(|&&x|x=="rx_stop").count(), 1);
    assert_eq!(std::fs::metadata(temp.0.join("frame-000001/sensor-u16le.bin")).unwrap().len(), 3120*2060*2);
    assert_eq!(t.registers, t.original);
}

#[test]
fn real_reset_after_diagnostic_failure_still_aborts_without_stale_restore() {
    let status = std::process::Command::new(std::env::current_exe().unwrap())
        .args(["--exact", "transient_diagnostic_read_failure_keeps_iso_receiver_running_to_complete_frame"])
        .env("PHASEONE_TEST_DIAGNOSTIC_FAILURE_CHILD", "1")
        .env("PHASEONE_TEST_DIAGNOSTIC_RESET", "1")
        .env("PHASEONE_CAPTURE_TRACE_SIGNALS", "1").status().unwrap();
    assert!(status.success());
}

#[test]
fn unchanged_iso_refreshes_native_gain_only_while_transfer_is_off() {
    let mut t = Mock::new(); let d = t.device(); let temp = Temp::new();
    capture::listen_with_rearm_delay(&mut t, &d, 50, &temp.0,
        Duration::from_secs(5), 3, Duration::ZERO, |_| {}).unwrap();
    for epoch in [1, 2] {
        let refresh = t.write_epochs.iter().position(|&(n,a,_)|n==epoch&&a==IS+0x12c).unwrap();
        let disabled = t.write_epochs.iter().position(|&(n,a,v)|n==epoch&&a==TS+8&&v==0).unwrap();
        let enabled = t.write_epochs.iter().position(|&(n,a,v)|n==epoch&&a==TS+8&&v==1).unwrap();
        assert!(disabled < refresh && refresh < enabled);
        assert_eq!(t.write_epochs[refresh].2, 0xabcd0000, "preserve upper bits at unchanged ISO50");
    }
    assert_eq!(t.write_epochs.iter().filter(|(_,a,_)|*a==IS+0x104).count(),2,
               "do not reinitialize image mode between frames");
    let log = std::fs::read_to_string(temp.0.join("session-restore.jsonl")).unwrap();
    assert_eq!(log.matches("frame_gain_prepared").count(), 2);
    assert_eq!(t.registers, t.original);
}

#[test]
fn stale_entry_transfer_parameters_are_neutralized_after_frame() {
    let mut t = Mock::new();
    t.registers.insert(TS, 0xdead0800);
    t.registers.insert(TS+4, 0x10005);
    let d = t.device();let temp = Temp::new();
    capture::capture(&mut t,&d,50,&temp.0,Duration::from_secs(5),|_|{}).unwrap();
    assert_eq!(t.registers[&TS],0xdead0000);
    assert_eq!(t.registers[&(TS+4)],0xff);
    assert_eq!(t.registers[&(TS+8)],0);
    assert!(t.actions.iter().position(|a|*a=="camera_disable").unwrap()<t.actions.iter().position(|a|*a=="rx_stop").unwrap());
    let log=std::fs::read_to_string(temp.0.join("restore.jsonl")).unwrap();
    assert_eq!(log.matches("release_transfer_parameter").count(),2);
}

#[test]
fn local_topology_error_stops_host_without_inventing_reset_or_stale_writes() {
    let mut t=Mock::new();let d=t.device();t.local_topology_error=true;
    let temp=Temp::new();let error=capture::capture(&mut t,&d,50,&temp.0,Duration::from_secs(5),|_|{}).unwrap_err();
    let message=format!("{error:#}");assert!(message.contains("GET_INFO local generation"));
    assert!(!message.contains("bus reset"));assert_eq!(t.generation,7);
    assert_eq!(t.actions,["rx_start","camera_enable","rx_stop"]);
    assert!(!temp.0.join("sensor-u16le.bin").exists());
}
