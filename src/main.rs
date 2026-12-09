use anyhow::{bail, ensure, Context, Result};
use phaseone::{
    capture,
    device::{self, Device},
    rom::Rom,
    transport::{Native, Transport},
};
use serde_json::{json, Value};
use std::{
    collections::BTreeMap,
    io::{self, Write},
    path::Path,
    time::Duration,
};

fn emit(mut value: Value) {
    if let Some(object) = value.as_object_mut() {
        if let Ok(elapsed) = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH) {
            object.insert("event_unix_ms".into(), json!(elapsed.as_millis() as u64));
        }
    }
    let stdout = io::stdout();
    let mut out = stdout.lock();
    let _ = serde_json::to_writer(&mut out, &value);
    let _ = out.write_all(b"\n");
    let _ = out.flush();
}
fn described_device(device: &Device) -> Result<Value> {
    let mut value=serde_json::to_value(device)?;
    value.as_object_mut().context("device serialization")?.insert("decode_plan".into(),serde_json::to_value(phaseone::decode_profile::plan_for_device(device))?);
    if phaseone::enhanced_capture::is_enhanced(device) {
        value["capture_backend"] = json!("phase-one-enhanced");
        value["capture_hardware_validated"] = json!(false);
    }
    Ok(value)
}
fn options(args: &[String]) -> Result<BTreeMap<String, String>> {
    ensure!(args.len() % 2 == 0, "options require values");
    let mut result = BTreeMap::new();
    for pair in args.chunks_exact(2) {
        ensure!(pair[0].starts_with("--"), "unexpected argument {}", pair[0]);
        ensure!(
            result.insert(pair[0].clone(), pair[1].clone()).is_none(),
            "duplicate option {}",
            pair[0]
        );
    }
    Ok(result)
}
fn validate(options: &BTreeMap<String, String>, allowed: &[&str]) -> Result<()> {
    for key in options.keys() {
        ensure!(allowed.contains(&key.as_str()), "unknown option {key}");
    }
    Ok(())
}
fn required<'a>(opts: &'a BTreeMap<String, String>, key: &str) -> Result<&'a str> {
    opts.get(key)
        .map(String::as_str)
        .with_context(|| format!("{key} is required"))
}
#[cfg(target_os = "linux")]
fn device_paths() -> Result<Vec<String>> {
    let mut paths = Vec::new();
    for entry in std::fs::read_dir("/dev")? {
        let entry = entry?;
        let name = entry.file_name();
        let name = name.to_string_lossy();
        if name
            .strip_prefix("fw")
            .is_some_and(|s| !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit()))
        {
            paths.push(entry.path().to_string_lossy().into_owned());
        }
    }
    paths.sort();
    Ok(paths)
}
#[cfg(not(target_os = "linux"))]
fn device_paths() -> Result<Vec<String>> {
    bail!("device probe requires Linux firewire-cdev; use inspect-rom FILE for offline analysis")
}
fn main_command(args: &[String]) -> Result<()> {
    let command=args.first().context("usage: phaseone listen --device PATH --iso 50 --output DIR | probe [--device /dev/fwN] | inspect-rom FILE | set-iso --device PATH --iso 50 | capture --device PATH --iso 50 --output DIR --timeout 60")?;
    if command == "decoder-catalog" {
        ensure!(args.len()==1,"decoder-catalog accepts no options");
        emit(json!({"event":"decoder-catalog","scope":"Capture One 9 FireWire provider catalog; recognition and stage availability are distinct","profiles":phaseone::decode_profile::catalog()}));
        return Ok(());
    }
    if command == "inspect-leaf-identity" {
        ensure!(args.len()==2,"usage: phaseone inspect-leaf-identity FILE (128 bytes)");
        let identity=phaseone::leaf_protocol::parse_identity_128(&std::fs::read(&args[1])?)?;
        let model=identity.sdk_model_type.and_then(phaseone::registry::lookup_leaf_model_type);
        emit(json!({"event":"leaf-identity","offline":true,"recognized":model.is_some(),"model":model,"identity":identity}));
        return Ok(());
    }
    if command == "inspect-rom" {
        ensure!(
            args.len() == 2,
            "usage: phaseone inspect-rom FILE (wire big endian)"
        );
        let rom = Rom::from_wire(&std::fs::read(&args[1])?)?;
        let device = Device::identify(&args[1], rom, 0)?;
        emit(json!({"event":"probe","offline":true,"devices":[described_device(&device)?]}));
        return Ok(());
    }
    let opts = options(&args[1..])?;
    match command.as_str() {
        "decode-p25" => {
            validate(&opts, &["--input", "--output"])?;
            emit(phaseone::p25_iiq::decode(Path::new(required(&opts, "--input")?),
                                           Path::new(required(&opts, "--output")?))?);
        }
        "board-status" => {
            validate(&opts,&[])?;
            emit(phaseone::board::status(Path::new("/")));
        }
        "board-backlight" => {
            validate(&opts,&["--device","--percent"])?;
            phaseone::board::set_backlight(Path::new("/"),required(&opts,"--device")?,
                required(&opts,"--percent")?.parse()?)?;
            emit(json!({"event":"backlight-updated","device":required(&opts,"--device")?}));
        }
        "apply-dark" => {
            validate(&opts,&["--meta","--dark-meta","--output"])?;
            emit(phaseone::black_calibration::apply_dark_files(Path::new(required(&opts,"--meta")?),
                Path::new(required(&opts,"--dark-meta")?),Path::new(required(&opts,"--output")?))?);
        }
        "capture-dark" => {
            validate(&opts,&["--device","--reference-meta","--output","--timeout"])?;
            let reference_path=Path::new(required(&opts,"--reference-meta")?);
            ensure!(std::fs::metadata(reference_path)?.len()<1024*1024,"oversized reference metadata");
            let reference:Value=serde_json::from_slice(&std::fs::read(reference_path)?)?;
            // Validate the saved frame before touching the camera.
            phaseone::black_calibration::H25DarkRequest::from_metadata(&reference)?;
            let path=required(&opts,"--device")?;
            let timeout=opts.get("--timeout").map(String::as_str).unwrap_or("90").parse::<u64>()?;
            let mut native=Native::open(path)?;let d=Device::discover(&mut native,path)?;
            emit(capture::capture_dark(&mut native,&d,&reference,Path::new(required(&opts,"--output")?),Duration::from_secs(timeout),emit)?);
        }
        "fetch-calibration" => {
            validate(&opts,&["--device","--output","--speed","--max-request"])?;
            let path=required(&opts,"--device")?;let output=Path::new(required(&opts,"--output")?);
            let mut native=Native::open(path)?;let d=Device::discover(&mut native,path)?;
            ensure!(d.provider=="phase-one-csr"&&d.recognized,"download requires an identified Phase One provider");
            let caps=d.capabilities.as_ref().context("camera capabilities unavailable")?;
            ensure!(!caps.enhanced_mode,"Enhanced calibration download not yet verified");
            ensure!(native.read(d.base("TSCSR")?+8)?==0,"stop image receiver before calibration download");
            let guid=u64::from_str_radix(&d.guid,16).context("invalid GUID")?;
            let identity=phaseone::calibration::CalibrationIdentity::read(&mut native,d.base("CSCSR")?,guid,d.serial.as_deref().context("missing serial")?,d.model_id.context("missing model")?)?;
            ensure!(identity.serial.bytes().all(|c|c.is_ascii_alphanumeric()||c==b'_'||c==b'-'),"invalid cache serial");
            let cache_path=output.join(format!("{}.download-cache.json",identity.serial));
            let cached=phaseone::calibration::CalibrationCache::load(&cache_path,&identity)?;let cache_hit=cached.is_some();
            let cache=if let Some(c)=cached{c}else{
                let speed:u8=opts.get("--speed").map(String::as_str).unwrap_or("1").parse()?;
                ensure!((speed as u32)<=caps.transfer>>24,"download speed exceeds camera capability");
                let max_request:u32=opts.get("--max-request").map(String::as_str).unwrap_or("512").parse()?;
                let encoder=phaseone::calibration::LinuxDownloadEncoder::new(speed,max_request)?;
                let c=phaseone::calibration::download(&mut native,identity,d.base("DLACSR")?,1u64<<32,Duration::from_secs(15),&encoder)?;
                c.save(&cache_path)?;c
            };
            let profile=if let Some(layout)=d.model_id.and_then(phaseone::decode_profile::phase_one_profile).and_then(|p|p.raw_layout.as_ref()) {
                ensure!(layout.width==caps.raw_width&&layout.height==caps.raw_height&&phaseone::decode_profile::sample_bytes_from_format(caps.pixel_format)==Some(layout.sample_bytes),"calibration render geometry/format mismatch");
                Some(cache.export_renderer_profile(output,layout.width,layout.height,&layout.cfa)?)
            }else{None};
            emit(json!({"event":"calibration-downloaded","identity":cache.identity,"sha256":cache.sha256,"cache_hit":cache_hit,"cache":cache_path,"renderer_profile":profile,"hardware_validation":"Linux encoder derived from original driver; first physical download still pending"}));
        }
        "calibration-identity" => {
            validate(&opts,&["--device"])?;
            let path=required(&opts,"--device")?;
            let mut native=Native::open(path)?;
            let d=Device::discover(&mut native,path)?;
            ensure!(d.provider=="phase-one-csr"&&d.recognized,"calibration CSR identity requires a known Phase One provider");
            let guid=u64::from_str_radix(&d.guid,16).context("invalid device GUID")?;
            let identity=phaseone::calibration::CalibrationIdentity::read(&mut native,d.base("CSCSR")?,guid,d.serial.as_deref().context("missing serial")?,d.model_id.context("missing model ID")?)?;
            emit(json!({"event":"calibration-identity","identity":identity,"read_only":true,"download_status":"fetch-calibration available; first physical download pending"}));
        }
        "features" => {
            validate(&opts, &["--device", "--initialize-query-context"])?;
            let path = required(&opts, "--device")?;
            let initialize = opts.get("--initialize-query-context").map(String::as_str).unwrap_or("0");
            ensure!(initialize == "0" || initialize == "1", "--initialize-query-context must be 0 or 1");
            let mut native = Native::open(path)?;
            let d = if initialize == "1" {
                Device::discover_with_feature_query(&mut native, path)?
            } else { Device::discover(&mut native, path)? };
            emit(json!({"event":"features", "device":described_device(&d)?, "explicit_feature_query":initialize=="1"}));
        }
        "recover" => {
            validate(&opts, &["--device", "--expected-guid"])?;
            let path = required(&opts, "--device")?;
            let guid = required(&opts, "--expected-guid")?;
            let mut native = Native::open(path)?;
            let d = Device::discover_identity(&mut native, path)?;
            device::check_recovery_protocol(&mut native, &d, guid)?;
            emit(device::recover_transfer(&mut native, &d, guid)?);
        }
        "probe" => {
            validate(&opts, &["--device"])?;
            if let Some(path) = opts.get("--device") {
                let mut native = Native::open(path)?;
                let mut device = Device::discover(&mut native, path)?;
                device.read_back_info(&mut native);
                emit(json!({"event":"probe","devices":[described_device(&device)?],"errors":[]}));
            } else {
                let paths = device_paths()?;
                let mut devices = Vec::new();
                let mut errors = Vec::new();
                for path in paths {
                    match Native::open(&path).and_then(|mut transport| {
                        let mut device = Device::discover(&mut transport, &path)?;
                        device.read_back_info(&mut transport);
                        Ok(device)
                    }) {
                        Ok(d) => devices.push(described_device(&d)?),
                        Err(e) => errors.push(json!({"device":path,"error":format!("{e:#}")})),
                    }
                }
                emit(json!({"event":"probe","devices":devices,"errors":errors}));
            }
        }
        "status" => {
            validate(&opts, &["--device"])?;
            let path = required(&opts, "--device")?;
            let mut native = Native::open(path)?;
            let d = Device::discover(&mut native, path)?;
            let status = device::status(&mut native, &d)?;
            emit(json!({"event":"status","device":path,"status":status}));
        }
        "set-iso" => {
            validate(&opts, &["--device", "--iso"])?;
            let path = required(&opts, "--device")?;
            let iso = required(&opts, "--iso")?.parse::<u32>()?;
            let mut native = Native::open(path)?;
            let d = Device::discover(&mut native, path)?;
            let gain = device::set_iso(&mut native, &d, iso)?;
            emit(
                json!({"event":"complete","operation":"set-iso","device":path,"iso":iso,"gain_readback":gain,"software_gain":d.features.as_ref().and_then(|f|f.iso.options.iter().find(|o|o.iso==iso)).map(|o|o.software_factor).unwrap_or(1),"guid":d.guid}),
            );
        }
        "capture" | "capture-remote-once" => {
            validate(&opts, &["--device", "--iso", "--output", "--timeout", "--calibration-dir"])?;
            let path = required(&opts, "--device")?;
            let iso = opts
                .get("--iso")
                .map(String::as_str)
                .unwrap_or("50")
                .parse::<u32>()?;
            let timeout = opts
                .get("--timeout")
                .map(String::as_str)
                .unwrap_or("60")
                .parse::<u64>()?;
            let output = Path::new(required(&opts, "--output")?);
            let mut native = Native::open(path)?;
            let d = Device::discover(&mut native, path)?;
            if command == "capture" && phaseone::enhanced_capture::is_enhanced(&d) {
                emit(phaseone::enhanced_capture::capture(
                    &mut native, &d, opts.get("--iso").map(|_| iso), output,
                    Duration::from_secs(timeout), emit,
                )?);
                return Ok(());
            }
            if command == "capture-remote-once" {
                phaseone::remote_capture::RemoteCaptureRequest::for_h25(&d)?;
            }
            let calibration_dir=phaseone::calibration::capture_calibration_directory(opts.get("--calibration-dir").map(String::as_str));
            let calibration=phaseone::calibration::prepare_capture(&mut native,&d,calibration_dir.as_deref(),emit);
            let capture_fn = if command == "capture-remote-once" {
                capture::capture_remote_once
            } else {
                capture::capture_with_calibration
            };
            emit(capture_fn(
                &mut native,
                &d,
                iso,
                output,
                Duration::from_secs(timeout),
                &calibration,
                emit,
            )?);
        }
        "listen" => {
            validate(
                &opts,
                &[
                    "--device",
                    "--iso",
                    "--output",
                    "--frame-timeout",
                    "--frames",
                    "--rearm-delay-ms",
                    "--calibration-dir",
                    "--expected-guid",
                    "--expected-protocol",
                ],
            )?;
            let path = required(&opts, "--device")?;
            let iso = opts
                .get("--iso")
                .map(String::as_str)
                .unwrap_or("50")
                .parse::<u32>()?;
            let timeout = opts
                .get("--frame-timeout")
                .map(String::as_str)
                .unwrap_or("15")
                .parse::<u64>()?;
            let frames = opts
                .get("--frames")
                .map(String::as_str)
                .unwrap_or("0")
                .parse::<u64>()?;
            let mut native = Native::open(path)?;
            let d = Device::discover(&mut native, path)?;
            // A /dev/fwN number can be reassigned between the GUI probe and
            // launching this process. The rediscovery above is read-only.
            validate_listen_identity(&d.guid, d.capture_protocol,
                opts.get("--expected-guid").map(String::as_str),
                opts.get("--expected-protocol").map(String::as_str))?;
            if opts.get("--expected-protocol").is_some_and(|v| v == "enhanced") {
                ensure!(d.enhanced_ui_candidate, "Enhanced capability preflight failed: {}",
                    d.enhanced_capture_reason.as_deref().or(d.capability_error.as_deref()).unwrap_or("incomplete discovery"));
            }
            let rearm_delay_ms = opts.get("--rearm-delay-ms")
                .map(|s| s.parse::<u64>()).transpose()?
                .unwrap_or(capture::DEFAULT_REARM_DELAY.as_millis() as u64);
            if phaseone::enhanced_capture::is_enhanced(&d) {
                emit(phaseone::enhanced_capture::listen(
                    &mut native, &d, opts.get("--iso").map(|_| iso),
                    Path::new(required(&opts, "--output")?), Duration::from_secs(timeout),
                    frames, Duration::from_millis(rearm_delay_ms), emit,
                )?);
                return Ok(());
            }
            let calibration_dir=phaseone::calibration::capture_calibration_directory(opts.get("--calibration-dir").map(String::as_str));
            let calibration=phaseone::calibration::prepare_capture(&mut native,&d,calibration_dir.as_deref(),emit);
            emit(capture::listen_with_calibration(
                &mut native,
                &d,
                iso,
                Path::new(required(&opts, "--output")?),
                Duration::from_secs(timeout),
                frames,
                Duration::from_millis(rearm_delay_ms),
                &calibration,
                emit,
            )?);
        }
        "models" => {
            validate(&opts, &[])?;
            emit(
                json!({"event":"probe","factory_models":phaseone::registry::models(),"leaf_sdk_models":phaseone::registry::leaf_models(),"scope":"Capture One 9 native model and FireWire driver manifests; Leaf SDK catalog includes non-FireWire legacy entries; live model identity and functional support are separate"}),
            );
        }
        _ => bail!("unknown command {command}"),
    }
    Ok(())
}
fn validate_listen_identity(guid: &str, protocol: Option<&str>, expected_guid: Option<&str>,
                            expected_protocol: Option<&str>) -> Result<()> {
    if let Some(expected) = expected_guid {
        ensure!(expected.len()==16 && expected.bytes().all(|b| b.is_ascii_hexdigit()) && guid.eq_ignore_ascii_case(expected),
                "camera GUID changed since selection");
    }
    if let Some(expected) = expected_protocol {
        ensure!(matches!(expected, "enhanced" | "legacy"), "invalid expected protocol");
        ensure!(protocol == Some(expected), "camera capture protocol changed or unavailable");
    }
    Ok(())
}

#[cfg(test)]
mod listen_guard_tests {
    use super::validate_listen_identity as check;
    #[test]
    fn mismatched_or_unknown_live_identity_cannot_use_stale_ui_authorization() {
        assert!(check("Aa00000000000000",Some("enhanced"),Some("aa00000000000000"),Some("enhanced")).is_ok());
        assert!(check("BB00000000000000",Some("enhanced"),Some("aa00000000000000"),Some("enhanced")).is_err());
        assert!(check("aa00000000000000",Some("legacy"),Some("aa00000000000000"),Some("enhanced")).is_err());
        assert!(check("aa00000000000000",None,Some("aa00000000000000"),Some("legacy")).is_err());
        assert!(check("aa00000000000000",Some("legacy"),None,Some("unknown")).is_err());
        assert!(check("aa00000000000000",Some("legacy"),None,None).is_ok());
    }
}

fn main() {
    capture::install_signal_handlers();
    let args: Vec<_> = std::env::args().skip(1).collect();
    if let Err(e) = main_command(&args) {
        emit(json!({"event":"error","error":format!("{e:#}")}));
        std::process::exit(1)
    }
}
