//! Finite RAW acquisition only. No UI, rendering, calibration or background loop.
mod diagnostic_rx;
use diagnostic_rx::Receiver;
use anyhow::{bail, ensure, Context, Result};
use phaseone_raw_backend::{
    abi,
    camera::{power_mode_value, Camera, Journal},
    frame::{FrameWriter, PayloadLayout},
    Device, IsoConfig,
};
use serde_json::{json, Value};
use std::{
    env,
    fs::{self, OpenOptions},
    io::Write,
    mem::{offset_of, size_of},
    path::PathBuf,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};

static CANCELLED: AtomicBool = AtomicBool::new(false);
extern "C" fn cancel(_: libc::c_int) {
    CANCELLED.store(true, Ordering::Relaxed);
}

struct Options {
    mode: String,
    device: PathBuf,
    out: PathBuf,
    guid: u64,
    wait: Duration,
    power_mode: Option<u32>,
    calibration_on_connect: bool,
    iso_header_bytes: u32,
    rx_mode: String,
    iso: u32,
}
fn usage() -> &'static str {
    "phaseone-raw <probe|empty|capture|calibration> --device /dev/fwN --guid 16hex --out NEW_DIRECTORY [--wait-seconds 1800] [--iso 50] [--power-mode current|normal|ultra-low] [--calibration-on-connect yes|no] [--iso-header-bytes 8|16|248] [--rx-mode ppb|buffer-fill]\nphaseone-raw abi\nphaseone-raw models\nphaseone-raw inspect-rom ROM_FILE\nphaseone-raw enhanced-status STATUS_WORD\nphaseone-raw enhanced-iib PAYLOAD_FILE\nCapture is one external-shutter Legacy frame (default ISO50). It never automatically rearms. ISO software gain is recorded as metadata; stored RAW samples are never scaled. Buffer-fill is an explicit H25 receive-path diagnostic."
}
fn options() -> Result<Option<Options>> {
    let mut args = env::args().skip(1);
    let mode = args.next().unwrap_or_else(|| "help".into());
    if mode == "help" || mode == "--help" || mode == "-h" {
        println!("{}", usage());
        return Ok(None);
    }
    if mode == "abi" {
        println!("{}", abi_report());
        return Ok(None);
    }
    if mode == "enhanced-status" {
        let value=args.next().context("enhanced-status requires one status quadlet (decimal or 0xhex)")?;
        ensure!(args.next().is_none(),"enhanced-status accepts one quadlet");
        let word=if let Some(hex)=value.strip_prefix("0x") {u32::from_str_radix(hex,16)?} else {value.parse::<u32>()?};
        let status=phaseone_raw_backend::enhanced::TransferStatus::decode(word)?;
        println!("{}",json!({"status":status,"source":"Enhanced group4+0x08","camera_accessed":false}));
        return Ok(None);
    }
    if mode == "enhanced-iib" {
        let path=args.next().context("enhanced-iib requires the original 0x2820 payload file")?;
        ensure!(args.next().is_none(),"enhanced-iib accepts one file");
        let bytes=fs::read(path)?;
        ensure!(bytes.len()<=32*1024*1024,"ImageInfoBlock exceeds local offline bound");
        let tags=phaseone_raw_backend::enhanced::parse_image_info(&bytes)?;
        println!("{}",json!({"tags":tags,"tag_semantics_inferred":false,"camera_accessed":false}));
        return Ok(None);
    }
    if mode == "models" {
        ensure!(args.next().is_none(), "models takes no arguments");
        println!("{}", json!({"schema_version":1,"scope":phaseone_raw_backend::catalog::SCOPE,
            "source_sha256":phaseone_raw_backend::catalog::SOURCE_SHA256,
            "factory_models":phaseone_raw_backend::catalog::models(),
            "capture_policy":"agent and available controls are selected from live capabilities, not model names",
            "hardware_validated_models":["LightPhase BB010542","H25 CC001454"],
            "unimplemented_agents":["phase-one-enhanced","leaf-sbp2"],
            "partial_enhanced_components":["group4 resolver","connection prefix","shutter registers","transfer state and commands","hardware WB","IIB structural parser","independent tagged-stream assembler"],
            "enhanced_live_capture_enabled":false}));
        return Ok(None);
    }
    if mode == "inspect-rom" {
        let path=args.next().context("inspect-rom requires a ROM file")?;
        ensure!(args.next().is_none(), "inspect-rom accepts one ROM file");
        let rom=phaseone_raw_backend::rom::Rom::parse(&fs::read(path)?)?;
        let identities:Vec<_>=rom.identity.units.iter().map(|unit|json!({
            "unit":unit,"catalog_model":unit.specifier.zip(unit.version).and_then(|(s,v)|phaseone_raw_backend::catalog::lookup_unit(s,v)),
            "capture_ready":false,"reason":"ROM identifies a model; live capability/geometry reads are still required"})).collect();
        println!("{}",json!({"schema_version":1,"guid":format!("{:016x}",rom.identity.guid),"units":identities,"camera_accessed":false}));
        return Ok(None);
    }
    ensure!(
        ["probe", "empty", "capture", "calibration"].contains(&mode.as_str()),
        "unknown mode; {}",
        usage()
    );
    let mut device = None;
    let mut out = None;
    let mut guid = None;
    let mut wait = 1800u64;
    let mut power_mode = None;
    let mut calibration_on_connect = false;
    let mut iso_header_bytes = 8u32;
    let mut rx_mode = "ppb".to_string();
    let mut iso = 50;
    while let Some(key) = args.next() {
        let value = args
            .next()
            .with_context(|| format!("missing value for {key}"))?;
        match key.as_str() {
            "--device" => device = Some(PathBuf::from(value)),
            "--out" => out = Some(PathBuf::from(value)),
            "--guid" => {
                ensure!(
                    value.len() == 16 && value.bytes().all(|v| v.is_ascii_hexdigit()),
                    "GUID must be 16 hexadecimal characters"
                );
                guid = Some(u64::from_str_radix(&value, 16)?);
            }
            "--wait-seconds" => wait = value.parse()?,
            "--iso" => iso = value.parse()?,
            "--rx-mode" => rx_mode = value,
            "--iso-header-bytes" => iso_header_bytes = value.parse()?,
            "--calibration-on-connect" => {
                calibration_on_connect = match value.as_str() {
                    "yes" => true,
                    "no" => false,
                    _ => bail!("--calibration-on-connect expects yes or no"),
                }
            }
            "--power-mode" => {
                power_mode = match value.as_str() {
                    "current" => None,
                    "normal" => Some(0),
                    "ultra-low" => Some(4),
                    _ => bail!("unknown PowerMode selection"),
                }
            }
            _ => bail!("unknown option {key}"),
        }
    }
    ensure!((1..=1800).contains(&wait), "wait must be 1..1800 seconds");
    ensure!(iso>0 && iso<=65535, "ISO must fit the original positive low16 field");
    ensure!(iso==50 || mode=="capture", "nondefault ISO is only valid for capture");
    ensure!(matches!(rx_mode.as_str(), "ppb" | "buffer-fill"), "RX mode must be ppb or buffer-fill");
    ensure!(rx_mode == "ppb" || (iso_header_bytes == 8 && matches!(mode.as_str(), "empty" | "capture")), "buffer-fill requires capture/empty and no PPB extended header");
    ensure!(matches!(iso_header_bytes, 8 | 16 | 248), "ISO header bytes must be 8, 16 or 248");
    ensure!(iso_header_bytes == 8 || matches!(mode.as_str(), "empty" | "capture"), "extended ISO headers require empty or capture mode");
    ensure!(
        power_mode.is_none() || mode == "capture",
        "explicit PowerMode is only valid in capture mode"
    );
    ensure!(
        !calibration_on_connect || mode == "capture",
        "calibration-on-connect is only valid for capture"
    );
    Ok(Some(Options {
        mode,
        device: device.context("--device is required")?,
        out: out.context("--out is required")?,
        guid: guid.context("--guid is required")?,
        wait: Duration::from_secs(wait),
        power_mode,
        calibration_on_connect,
        iso_header_bytes,
        rx_mode,
        iso,
    }))
}
fn abi_report() -> Value {
    json!({
        "pointer_bytes":size_of::<usize>(),
        "sizes":{"get_info":size_of::<abi::GetInfo>(),"bus_reset":size_of::<abi::BusReset>(),"send_request":size_of::<abi::SendRequest>(),
            "create_iso_context":size_of::<abi::CreateIsoContext>(),"queue_iso":size_of::<abi::QueueIso>(),"start_iso":size_of::<abi::StartIso>(),"stop_iso":size_of::<abi::Handle>(),"resource":size_of::<abi::IsoResource>()},
        "offsets":{"get_info.rom":offset_of!(abi::GetInfo,rom),"get_info.bus_reset":offset_of!(abi::GetInfo,bus_reset),"get_info.card":offset_of!(abi::GetInfo,card),
            "request.offset":offset_of!(abi::SendRequest,offset),"request.closure":offset_of!(abi::SendRequest,closure),"request.data":offset_of!(abi::SendRequest,data),"request.generation":offset_of!(abi::SendRequest,generation),
            "context.closure":offset_of!(abi::CreateIsoContext,closure),"context.handle":offset_of!(abi::CreateIsoContext,handle),"queue.size":offset_of!(abi::QueueIso,size)},
        "ioctls":{"get_info":abi::GET_INFO,"send_request":abi::SEND_REQUEST,"create_iso_context":abi::CREATE_ISO_CONTEXT,"queue_iso":abi::QUEUE_ISO,"start_iso":abi::START_ISO,
            "stop_iso":abi::STOP_ISO,"allocate_iso_resource":abi::ALLOCATE_ISO_RESOURCE,"deallocate_iso_resource":abi::DEALLOCATE_ISO_RESOURCE,"get_speed":abi::GET_SPEED},
        "async":{"allocate_size":size_of::<abi::Allocate>(),"response_size":size_of::<abi::SendResponse>(),
            "allocate_region_end":offset_of!(abi::Allocate,region_end),"response_data":offset_of!(abi::SendResponse,data),"response_handle":offset_of!(abi::SendResponse,handle),
            "request2_data":abi::REQUEST2_DATA_OFFSET,"request2_source":24,"request2_destination":28,"request2_generation":36,
            "allocate_ioctl":abi::ALLOCATE,"deallocate_ioctl":abi::DEALLOCATE,"response_ioctl":abi::SEND_RESPONSE},
        "mc":{"set_channels_size":size_of::<abi::SetIsoChannels>(),"set_channels_handle":offset_of!(abi::SetIsoChannels,handle),
            "event_size":size_of::<abi::IsoMcInterrupt>(),"event_completed":offset_of!(abi::IsoMcInterrupt,completed),
            "set_channels_ioctl":abi::SET_ISO_CHANNELS,"event_type":abi::EVENT_ISO_INTERRUPT_MULTICHANNEL}
    })
}
fn save(path: impl Into<PathBuf>, value: &impl serde::Serialize) -> Result<()> {
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path.into())?;
    file.write_all(&serde_json::to_vec_pretty(value)?)?;
    writeln!(file)?;
    file.sync_all()?;
    Ok(())
}
fn stream_parameters(camera: &mut Camera) -> Result<(usize, u8)> {
    let transfer = camera.read(0xf83a006c)?;
    let path = camera.device.path_speed()?;
    ensure!(
        transfer >> 24 <= 5 && path <= 5,
        "invalid camera/path speed enumeration"
    );
    let speed = path.min(transfer >> 24).min(2) as u8;
    let capacity = (1024u32 << speed).min(transfer & 0x00ff_fffc) as usize;
    ensure!(
        capacity >= 2048,
        "native SetupAndStart requires packet size above 2047"
    );
    camera.journal.record("stream_parameters",json!({"cs6c":transfer,"path_speed":path,
        "selected_speed":speed,"packet_bytes":capacity,"source":"CaptureCore speed_candidates/stream_setup_and_start"}))?;
    Ok((capacity, speed))
}
fn queue(receiver: &mut Receiver) -> Result<()> {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let p = receiver.queue_all()?;
        if p.complete {
            return Ok(());
        }
        ensure!(
            Instant::now() < deadline,
            "DMA queue did not accept all finite slots"
        );
        if p.accepted_this_call == 0 {
            std::thread::sleep(Duration::from_millis(10));
        }
    }
}
fn snapshot(out: &PathBuf, rx: &mut Receiver) -> Result<Value> {
    rx.stop()?;
    let mut snap = rx.snapshot()?;
    let bytes = std::mem::take(&mut snap.bytes);
    let mut data = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(out.join("dma-stopped.bin"))?;
    data.write_all(&bytes)?;
    data.sync_all()?;
    save(out.join("dma-stopped.json"), &snap.metadata)?;
    Ok(snap.summary)
}
fn empty(options: &Options, camera: &mut Camera) -> Result<Value> {
    ensure!(camera.facts.sensor_bytes>0, "empty-queue test requires established image geometry");
    ensure!(
        camera.read(0xf8380008)? == 0,
        "camera transfer active; empty queue test refused"
    );
    let (capacity, _) = stream_parameters(camera)?;
    let overhead = if camera.facts.private_packet_header {
        4
    } else {
        0
    };
    let slots = (camera.facts.sensor_bytes as usize).div_ceil(capacity - overhead) + 256;
    let mut rx = Receiver::open(
        &camera.device,
        &options.rx_mode,
        IsoConfig {
            channel: 0,
            bandwidth: 4915,
            slot_count: slots,
            slot_size: capacity,
            interrupt_every: 1,
            tags: 15,
        },
        options.iso_header_bytes,
        Duration::from_secs(5),
    )?;
    queue(&mut rx)?;
    let (_, ready) = rx.start()?;
    camera.journal.record("empty_rx_ready", json!(ready))?;
    let mut error = None;
    match rx.poll_batch(Duration::from_secs(2)) {
        Ok(None) => {}
        Ok(Some(_)) => error = Some("unexpected payload with camera transfer disabled".to_owned()),
        Err(e) => error = Some(format!("{e:#}")),
    }
    let snap = snapshot(&options.out, &mut rx)?;
    let bytes = fs::read(options.out.join("dma-stopped.bin"))?;
    let sentinel_ok = bytes.iter().all(|&v| v == 0xa5);
    let released = rx.release_resources(Duration::from_secs(3));
    let closed = rx.finish();
    ensure!(
        released.is_ok() && closed.is_ok(),
        "empty queue cleanup failed: {released:?} {closed:?}"
    );
    ensure!(
        error.is_none() && sentinel_ok,
        "empty queue validation failed: {error:?}, sentinel={sentinel_ok}"
    );
    Ok(
        json!({"mode":"empty","rx_mode":options.rx_mode,"empty_queue_passed":true,"sentinel_ok":true,"snapshot":snap,"cleanup_ok":true}),
    )
}
fn capture(options: &Options, camera: &mut Camera) -> Result<Value> {
    camera.facts.policy.require_capture()?;
    // Validate the requested ISO before any connection or stream writes.
    let mut iso_plan = camera.iso_plan(options.iso)?;
    let (capacity, speed) = stream_parameters(camera)?;
    ensure!(options.rx_mode == "ppb" || (camera.facts.model_code == 0x50 && capacity == 4096 && speed == 2), "buffer-fill trial requires H25 S400/4096");
    let header = if camera.facts.private_packet_header {
        4
    } else {
        0
    };
    let image_packets = (camera.facts.sensor_bytes as usize).div_ceil(capacity - header);
    let slots = image_packets + 256;
    let layout = if header == 4 {
        PayloadLayout::SequenceHeader {
            tag: 0x40,
            mask: 0xffffff,
            first: 1,
        }
    } else {
        PayloadLayout::Plain
    };
    let mut writer = FrameWriter::new(&options.out, camera.facts.sensor_bytes, capacity, layout)?;
    let mut receiver = None;
    let mut enable_attempted = false;
    let mut connection_attempted = false;
    let mut stream_configuration_attempted = false;
    let original_mode = camera.facts.camera_mode;
    let mut mode_change_attempted = false;
    let mut connection_calibration = None;
    let mut before = None;
    let mut after = None;
    let mut exposure_iso = None;
    let mut event_prefix_bytes = 0u64;
    let mut event_pixel_bytes = 0u64;
    let mut event_pixel_nonzero = 0u64;
    let mut events = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(options.out.join("iso-events.jsonl"))?;
    let acquisition = (|| -> Result<()> {
        connection_attempted = true;
        camera.prepare_connection()?;
        if let Some(selected) = options.power_mode {
            let original = original_mode.context("native current CameraMode unavailable")?;
            let target = power_mode_value(
                original,
                selected,
                camera.facts.primary_capabilities,
                camera.facts.secondary_capabilities,
            )?;
            mode_change_attempted = true;
            camera.select_camera_mode(target)?;
        }
        let native_hardware_wb=camera.facts.policy.legacy_hardware_wb_supported;
        if native_hardware_wb {
            iso_plan=camera.prepare_iso(options.iso)?;
            camera.initialize_hardware_white_balance()?;
        }
        if options.calibration_on_connect {
            let path = options.out.join("connection-calibration");
            fs::create_dir(&path)?;
            let result = phaseone_raw_backend::calibration::download(camera, &path, &CANCELLED)?;
            save(path.join("result.json"), &result)?;
            let complete = result["calibration_download_complete"] == true;
            connection_calibration = Some(result);
            ensure!(complete, "native connection calibration download failed");
        }
        if !native_hardware_wb { iso_plan=camera.prepare_iso(options.iso)?; }
        before = Some(camera.read(0xf83a0060)?);
        receiver = Some(Receiver::open(
            &camera.device,
            &options.rx_mode,
            IsoConfig {
                channel: 0,
                bandwidth: 4915,
                slot_count: slots,
                slot_size: capacity,
                interrupt_every: 1,
                tags: 15,
            },
            options.iso_header_bytes,
            Duration::from_secs(5),
        )?);
        let rx = receiver.as_mut().unwrap();
        queue(rx)?;
        let (channel, ready) = rx.start()?;
        camera.journal.record("host_rx_ready", json!(ready))?;
        stream_configuration_attempted = true;
        camera.configure_stream(channel, speed, capacity as u16)?;
        enable_attempted = true;
        camera.enable_transfer()?;
        camera.journal.record("armed",json!({"iso":options.iso,"iso_plan":iso_plan,"single_frame":true,"first_packet_wait_seconds":options.wait.as_secs(),
            "readiness_scope":"host_rx_and_stream_command_ack","ccd_ready_verified":false,"iso_header_bytes":if options.rx_mode=="ppb"{options.iso_header_bytes}else{0},"rx_mode":options.rx_mode,
            "software_shutter_sent":false,"sensor_bytes":camera.facts.sensor_bytes,"expected_image_packets":image_packets,"dma_slots":slots,
            "camera_mode":camera.facts.camera_mode,"power_mode_requested":options.power_mode}))?;
        let mut deadline = Instant::now() + options.wait;
        let mut first = false;
        loop {
            ensure!(!CANCELLED.load(Ordering::Relaxed), "capture cancelled");
            ensure!(
                Instant::now() < deadline,
                "first-packet/readout deadline expired"
            );
            if let Some(batch) = rx.poll_batch(Duration::from_millis(200))? {
                writeln!(
                    events,
                    "{}",
                    batch.evidence
                )?;
                for packet in batch.packets {
                    event_prefix_bytes += packet.event_payload.len() as u64;
                    let word = packet.header_word;
                    let done = writer.push(
                        packet.index as u64,
                        word,
                        packet.timestamp,
                        &packet.payload,
                    )?;
                    ensure!(
                        packet.issues.is_empty(),
                        "ISO packet transport error: {:?}",
                        packet.issues
                    );
                    // Prefixes are retained in the raw event; these counters
                    // describe only validated image packets, never ISO headers
                    // or the camera's four-byte tag/sequence.
                    let is_image = if header == 4 && packet.payload.len() >= 4 {
                        let private = u32::from_be_bytes(packet.payload[..4].try_into().unwrap());
                        private >> 24 == 0x40 && (1..=image_packets as u32).contains(&(private & 0xffffff))
                    } else { header == 0 };
                    if is_image && packet.event_payload.len() > header {
                        let sample = &packet.event_payload[header..];
                        event_pixel_bytes += sample.len() as u64;
                        event_pixel_nonzero += sample.iter().filter(|&&b| b != 0).count() as u64;
                    }
                    if !first && writer.facts().sensor_bytes > 0 {
                        first = true;
                        // Original driver uses T*10ms after the first useful callback.
                        deadline = Instant::now()
                            + Duration::from_millis((image_packets as u64 * 10).max(1000));
                        camera.journal.record(
                            "first_image_data",
                            json!({"readout_timeout_ms":image_packets*10}),
                        )?;
                    }
                    if done {
                        break;
                    }
                }
                if writer.facts().transport_complete {
                    break;
                }
            }
        }
        if camera.facts.private_packet_header {
            let deadline = Instant::now() + Duration::from_secs(10);
            loop {
                let state = camera.read(0xf8380018)?;
                ensure!(
                    [0, 0x10, 0x20, 0x30, 0x40].contains(&state),
                    "unknown transfer state {state:#x}"
                );
                if state == 0x30 {
                    break;
                }
                ensure!(
                    Instant::now() < deadline,
                    "camera transfer completion timeout"
                );
                std::thread::sleep(Duration::from_millis(10));
            }
        }
        after = Some(camera.read(0xf83a0060)?);
        if iso_plan.direct_iso {
            exposure_iso=Some(camera.direct_exposure_metadata()?);
            camera.journal.record("exposure_iso_metadata",json!(exposure_iso))?;
        }
        Ok(())
    })();
    let acquisition_camera = camera.facts.clone();
    // Camera disable precedes STOP and all expensive file/hash operations.
    let stopped = if enable_attempted {
        camera.stop_camera()
    } else if stream_configuration_attempted {
        camera.configure_stream(0xff, 0, 0)
    } else {
        Ok(())
    };
    let mut cleanup_errors = Vec::new();
    if let Err(e) = &stopped {
        cleanup_errors.push(format!("camera disable: {e:#}"));
    }
    let mut snapshot_facts = None;
    if let Some(mut rx) = receiver.take() {
        match snapshot(&options.out, &mut rx) {
            Ok(v) => snapshot_facts = Some(v),
            Err(e) => cleanup_errors.push(format!("DMA snapshot: {e:#}")),
        }
        if let Err(e) = rx.release_resources(Duration::from_secs(3)) {
            cleanup_errors.push(format!("IRM release: {e:#}"));
        }
        if let Err(e) = rx.finish() {
            cleanup_errors.push(format!("RX close: {e:#}"));
        }
    }
    if mode_change_attempted {
        if let Some(original) = original_mode {
            if let Err(e) = camera.select_camera_mode(original) {
                cleanup_errors.push(format!("restore CameraMode: {e:#}"));
            }
        }
    }
    if connection_attempted {
        if let Err(e) = camera.disconnect_host() {
            cleanup_errors.push(format!("host disconnect: {e:#}"));
        }
    }
    if let Err(e) = writer.sync() {
        cleanup_errors.push(format!("file sync: {e:#}"));
    }
    events.flush()?;
    events.sync_all()?;
    let facts = writer.facts();
    let report = json!({"mode":"capture","camera":acquisition_camera,"camera_after_cleanup":camera.facts,"frame":facts,
        "iso_plan":iso_plan,"iso":options.iso,"exposure_iso":exposure_iso,
        "software_gain":exposure_iso.as_ref().map(|v|v.software_gain).or(iso_plan.software_gain),
        "initial_camera_mode":original_mode,"power_mode_requested":options.power_mode,"mode_restore_attempted":mode_change_attempted,
        "connection_calibration":connection_calibration,"iso_header_bytes":if options.rx_mode=="ppb"{options.iso_header_bytes}else{0},"rx_mode":options.rx_mode,
        "coherent_event_sample":{"payload_prefix_bytes":event_prefix_bytes,"pixel_prefix_bytes":event_pixel_bytes,
            "pixel_nonzero_bytes":event_pixel_nonzero,"entire_image_independently_observed":false},
        "counter_before":before,"counter_after":after,"new_exposure":before.is_some()&&after.is_some()&&before!=after,
        "acquisition_error":acquisition.err().map(|e|format!("{e:#}")),"cleanup_ok":cleanup_errors.is_empty(),"cleanup_errors":cleanup_errors,
        "dma_snapshot":snapshot_facts,"automatic_rearm":false,"pixel_processing_applied":false,"old_backend_called":false});
    Ok(report)
}
fn run() -> Result<()> {
    let Some(options) = options()? else {
        return Ok(());
    };
    fs::create_dir(&options.out).context("output must be a new directory")?;
    let journal = Journal::create(&options.out)?;
    let device = Device::open(&options.device)?;
    save(options.out.join("device.json"), &device.info)?;
    fs::write(
        options.out.join("configuration-rom.bin"),
        &device.info.rom.wire_bytes,
    )?;
    let mut camera = Camera::identify(device, options.guid, journal)?;
    let report = match options.mode.as_str() {
        "probe" => json!({"mode":"probe","camera":camera.facts,"camera_writes":false}),
        "empty" => empty(&options, &mut camera)?,
        "capture" => {
            // Selector/storage cameras need a HostConnect prefix before their
            // dimensions and ISO bitmap are valid. Every early failure unwinds
            // that prefix; ordinary LP/H25 executes no extra register access.
            let result=(||->Result<Value>{
                camera.initialize_deferred_features()?;
                capture(&options,&mut camera)
            })();
            match result {
                Ok(report)=>report,
                Err(error)=>{
                    let cleanup=camera.disconnect_host();
                    json!({"mode":"capture","camera":camera.facts,"acquisition_error":format!("{error:#}"),
                        "cleanup_ok":cleanup.is_ok(),"cleanup_error":cleanup.err().map(|e|format!("{e:#}")),
                        "automatic_rearm":false,"pixel_processing_applied":false})
                }
            }
        },
        "calibration" => {
            phaseone_raw_backend::calibration::download(&mut camera, &options.out, &CANCELLED)?
        }
        _ => unreachable!(),
    };
    save(options.out.join("result.json"), &report)?;
    camera.journal.record("finished", report.clone())?;
    if options.mode == "calibration" {
        ensure!(
            report["calibration_download_complete"] == true,
            "calibration download incomplete; evidence preserved"
        );
        ensure!(
            report["nonzero_bytes"].as_u64().unwrap_or(0) > 0,
            "calibration payload is all zero"
        );
    }
    if options.mode == "capture" {
        ensure!(
            report["acquisition_error"].is_null() && report["cleanup_ok"] == true,
            "capture failed; preserved evidence in {}",
            options.out.display()
        );
        ensure!(
            report["new_exposure"] == true,
            "no new exposure counter; not accepted as a new photograph"
        );
        ensure!(
            report["frame"]["pixel_content"] == "nonzero-unvalidated",
            "transport completed but pixels contain no scene signal; inspect result.json"
        );
    }
    Ok(())
}
fn main() {
    unsafe {
        libc::signal(libc::SIGTERM, cancel as *const () as libc::sighandler_t);
        libc::signal(libc::SIGINT, cancel as *const () as libc::sighandler_t);
    }
    if let Err(e) = run() {
        eprintln!("{e:#}");
        std::process::exit(1)
    }
}
