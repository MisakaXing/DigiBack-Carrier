//! Phase One Enhanced still-image acquisition over the normal cdev transport.
//! The wire body and per-image IIB are retained even when RAW development is
//! unavailable for that format or model.
use crate::{
    calibration, capture::CANCELLED, decode_profile, device::Device, transport::Transport,
};
use anyhow::{bail, ensure, Context, Result};
use phaseone_raw_backend::{
    connection::{self, RegisterIo},
    enhanced::{self, Capabilities, ConnectionReceipt, ImageInfoTag, TransferPhase},
    protocol::Descriptor,
};
use serde_json::{json, Value};
use std::{
    collections::BTreeMap,
    fs::{self, File, OpenOptions},
    io::{BufWriter, Write},
    path::Path,
    sync::atomic::Ordering,
    thread,
    time::{Duration, Instant},
};

const TS_PACKET: u32 = 0x78380000;
const TS_CHANNEL: u32 = 0xf8380004;
const TS_ENABLE: u32 = 0xf8380008;
const TS_HOST: u32 = 0x38380024;
const COUNTER: u32 = 0xf83a0060;
const END_SEQUENCE: usize = 0x00ff_ffff;
const MAX_CAPTURE_BYTES: usize = 400_000_000;
const MAX_INFO_BYTES: usize = 32 * 1024 * 1024;

fn cancelled() -> bool {
    CANCELLED.load(Ordering::Relaxed)
}

pub fn is_enhanced(device: &Device) -> bool {
    device.recognized
        && device.provider == "phase-one-csr"
        && device.capture_protocol == Some("enhanced")
}

/// Obtain the group-4 CSR from the actual unit when supplied. Never promote an
/// unqualified cached/mapped EMCSR to a real configuration-ROM entry.
fn capture_bases(device: &Device) -> Result<BTreeMap<u8, u64>> {
    let mut bases: BTreeMap<_, _> = [("TSCSR", 0x78), ("ISCSR", 0x79), ("CSCSR", 0x7a)]
        .into_iter()
        .map(|(name, key)| Ok((key, device.base(name)?)))
        .collect::<Result<_>>()?;
    // Device discovery may have added a compatibility mapping. Resolve it
    // again against the current capability word and the original ROM entries.
    if let Some(enhanced_base) = device
        .rom
        .units
        .iter()
        .find(|unit| unit.specifier_id == Some(0xe058) && unit.model_id == device.model_id)
        .and_then(|unit| unit.csr_bases.get("EMCSR"))
    {
        bases.insert(0x44, *enhanced_base);
    }
    for base in bases.values().copied().chain([device.base("DLACSR")?]) {
        ensure!(base > 0 && base < (1u64 << 48) && base % 4 == 0, "invalid capture CSR base");
    }
    Ok(bases)
}

/// Discovery only. CS38 describes the sample container width, *not* a
/// guaranteed renderable IIQ format. Session-time sensor/generation/stream and
/// post-receipt IIB checks remain mandatory.
pub fn check_ui_candidate(device: &Device, cap44: u32, cap48: u32, format: u32) -> Result<()> {
    ensure!(is_enhanced(device) && device.model_id.is_some(), "not a recognized Enhanced Phase One unit");
    enhanced::resolve_group4(&capture_bases(device)?, Capabilities { primary: cap44, secondary: cap48 })?;
    decode_profile::sample_bytes_from_format(format).context("unrecognized CS38 sample width")?;
    Ok(())
}

struct Session<'a, T> {
    io: &'a mut T,
    generation: u32,
    bases: BTreeMap<u8, u64>,
    clock: Instant,
    connection: ConnectionReceipt,
    saved_iso: Option<(u32, u32)>,
    shutter_attempted: bool,
    receiver_attempted: bool,
    channel_attempted: bool,
    begin_attempted: bool,
    eos_stopped: bool,
}

impl<T: Transport> Session<'_, T> {
    fn check_generation(&self) -> Result<()> {
        ensure!(
            self.io.checked_generation()? == self.generation,
            "bus reset during Enhanced capture; rediscover before sending commands"
        );
        Ok(())
    }

    fn connect(
        &mut self,
        device: &Device,
        caps: Capabilities,
        requested_iso: Option<u32>,
    ) -> Result<(usize, usize, usize)> {
        ensure!(!cancelled(), "Enhanced capture cancelled");
        let before = enhanced::read_status(self, caps)?;
        ensure!(
            matches!(
                before.phase,
                TransferPhase::Code00 | TransferPhase::Complete30
            ) && self.read_register(TS_ENABLE)? == 0,
            "camera transfer is already active"
        );
        if caps.host_present() {
            ensure!(
                self.read_register(TS_HOST)? == 0,
                "camera already reports a connected host"
            );
        }

        let mut receipt = ConnectionReceipt::default();
        let connected = enhanced::connect_prefix(
            self,
            caps,
            enhanced::ConnectOptions::default(),
            &mut receipt,
        );
        self.connection = receipt;
        connected?;

        let width = connection::sensor_read(self, caps.secondary, 0x783a0004)? as usize;
        let height = connection::sensor_read(self, caps.secondary, 0x783a0008)? as usize;
        let format = self.read_register(0xf83a0038)?;
        let sample_bytes = decode_profile::sample_bytes_from_format(format)
            .context("unrecognized CS38 sample width")? as usize;
        let buffer_bytes = width as u64 * (height as u64 + 8) * sample_bytes as u64;
        ensure!(
            width > 0 && height > 0 && buffer_bytes <= MAX_CAPTURE_BYTES as u64,
            "invalid Enhanced receive geometry"
        );

        if let Some(iso) = requested_iso {
            let base = connection::sensor_read(self, caps.secondary, 0x783a0030)?;
            let direct = caps.primary & (1 << 14) != 0;
            let bitmap = if direct {
                Some(connection::sensor_read(self, caps.secondary, 0xf83a0078)?)
            } else {
                None
            };
            let model = device.model_id.context("missing camera model")?;
            let plan =
                phaseone_raw_backend::policy::iso_plan(model, caps.primary, base, bitmap, iso)?;
            if direct {
                self.set_iso_field(0x7839014c, iso)?;
            } else if let Some(gain) = plan.gain_selector {
                self.set_iso_field(0x7839012c, gain)?;
            } else {
                ensure!(
                    iso == base,
                    "requested ISO needs a processing plan; use the camera setting"
                );
            }
        }
        self.shutter_attempted = true;
        enhanced::set_normal_shutter(self, caps, true)?;
        Ok((width, height, sample_bytes))
    }

    fn set_iso_field(&mut self, descriptor: u32, value: u32) -> Result<()> {
        let previous = self.read_register(descriptor)?;
        if descriptor == 0x7839012c {
            ensure!(previous <= 1, "unknown Enhanced gain selector");
        }
        self.saved_iso = Some((descriptor, previous));
        self.write_register(descriptor, value)?;
        ensure!(
            self.read_register(descriptor)? == value,
            "Enhanced ISO readback mismatch"
        );
        Ok(())
    }

    fn begin(
        &mut self,
        caps: Capabilities,
        packet_bytes: usize,
        slots: usize,
        speed: u32,
    ) -> Result<()> {
        self.check_generation()?;
        self.receiver_attempted = true;
        let channel = self.io.rx_start(packet_bytes as u32, slots as u32, speed)?;
        ensure!(channel < 64, "invalid allocated FireWire channel");
        self.channel_attempted = true;
        self.write_register(TS_PACKET, packet_bytes as u32)?;
        self.write_register(TS_CHANNEL, (speed << 16) | channel)?;
        self.begin_attempted = true;
        enhanced::begin_transfer_after_host_ready(self, caps)
    }

    fn cleanup(&mut self, caps: Capabilities, completed: bool) -> Result<()> {
        let mut errors = Vec::new();
        let mut record = |result: Result<()>| {
            if let Err(error) = result {
                errors.push(format!("{error:#}"));
            }
        };
        if self.begin_attempted && !self.eos_stopped {
            record(enhanced::stop_end_of_stream(self, caps, true).context("stop Enhanced EOS"));
        }
        if self.receiver_attempted {
            record(self.io.rx_quiesce().context("stop host ISO DMA"));
        }
        // Native success calls Streaming::Stop(true) after IIB and before
        // ReleaseChannel. A failed acquisition follows Stop(false).
        if self.begin_attempted && completed {
            record(
                self.write_register(enhanced::TRANSFER_COMMAND, 0x20)
                    .context("finish Enhanced transfer"),
            );
        }
        if self.channel_attempted {
            record(
                self.write_register(TS_PACKET, 0)
                    .context("clear TS packet length"),
            );
            record(
                self.write_register(TS_CHANNEL, 0xff)
                    .context("release TS channel"),
            );
        }
        if self.receiver_attempted {
            record(self.io.rx_stop().context("release host ISO receiver"));
        }
        if self.shutter_attempted {
            record(
                enhanced::set_normal_shutter(self, caps, false).context("disable Enhanced shutter"),
            );
        }
        if let Some((field, value)) = self.saved_iso.take() {
            record(
                self.write_register(field, value)
                    .context("restore original ISO"),
            );
        }
        let mut receipt = std::mem::take(&mut self.connection);
        record(
            enhanced::disconnect_prefix(self, caps, &mut receipt)
                .context("disconnect Enhanced host"),
        );
        ensure!(errors.is_empty(), "{}", errors.join("; "));
        Ok(())
    }
}

impl<T: Transport> RegisterIo for Session<'_, T> {
    fn read_register(&mut self, value: u32) -> Result<u32> {
        let descriptor = Descriptor::decode(value)?;
        self.check_generation()?;
        let word = self.io.read(descriptor.address(&self.bases)?)?;
        self.check_generation()?;
        Ok(descriptor.extract(word))
    }

    fn write_register(&mut self, value: u32, field: u32) -> Result<()> {
        let descriptor = Descriptor::decode(value)?;
        let old = if descriptor.width == 32 {
            0
        } else {
            self.check_generation()?;
            self.io.read(descriptor.address(&self.bases)?)?
        };
        self.check_generation()?;
        self.io.write(
            descriptor.address(&self.bases)?,
            descriptor.merge(old, field)?,
        )?;
        self.check_generation()
    }

    fn elapsed(&self) -> Duration {
        self.clock.elapsed()
    }
    fn sleep(&mut self, duration: Duration) {
        thread::sleep(duration);
    }
}

struct Packets {
    data: Vec<Option<Vec<u8>>>,
    packet_bytes: usize,
    highest: usize,
    received: usize,
    consumed_slots: usize,
}

struct CapturedFrame {
    packets: Packets,
    last_packet: usize,
    width: usize,
    height: usize,
    sample_bytes: usize,
    tags: Vec<ImageInfoTag>,
    metadata: Value,
}

#[derive(Clone, Copy)]
struct Timeouts {
    shutter: Option<Duration>,
    readout: Duration,
}

impl Packets {
    fn new(count: usize, packet_bytes: usize) -> Self {
        Self {
            data: vec![None; count],
            packet_bytes,
            highest: 0,
            received: 0,
            consumed_slots: 0,
        }
    }

    fn push(&mut self, payload: Vec<u8>) -> Result<()> {
        if payload.first() != Some(&0x40) {
            return Ok(());
        }
        ensure!(
            payload.len() >= 4 && payload.len() <= self.packet_bytes && payload.len() % 4 == 0,
            "invalid Enhanced image packet length {}",
            payload.len()
        );
        let number = u32::from_be_bytes([0, payload[1], payload[2], payload[3]]) as usize;
        if number == 0 || number == END_SEQUENCE {
            return Ok(());
        }
        ensure!(payload.len() > 4, "empty Enhanced image packet {number}");
        let slot = self
            .data
            .get_mut(number - 1)
            .context("Enhanced packet number exceeds the negotiated buffer")?;
        if let Some(previous) = slot {
            ensure!(
                *previous == payload,
                "conflicting Enhanced duplicate packet {number}"
            );
        } else {
            *slot = Some(payload);
            self.highest = self.highest.max(number);
            self.received += 1;
        }
        Ok(())
    }

    fn finish(&self, last: usize, mut output: impl Write) -> Result<usize> {
        ensure!(
            last > 0 && last <= self.data.len() && self.highest <= last,
            "invalid Enhanced last packet {last}, observed {}",
            self.highest
        );
        let mut written = 0;
        for (index, packet) in self.data[..last].iter().enumerate() {
            let packet = packet
                .as_ref()
                .with_context(|| format!("missing Enhanced packet {}", index + 1))?;
            ensure!(
                packet.len() > 4 && (packet.len() == self.packet_bytes || index + 1 == last),
                "short Enhanced packet {} before the end of the image",
                index + 1
            );
            output.write_all(&packet[4..])?;
            written += packet.len() - 4;
        }
        output.flush()?;
        Ok(written)
    }

    fn missing(&self, last: usize) -> Vec<usize> {
        self.data[..last]
            .iter()
            .enumerate()
            .filter_map(|(index, packet)| packet.is_none().then_some(index + 1))
            .collect()
    }

    fn check_completed(&self, last: usize) -> Result<()> {
        ensure!(
            last > 0 && last <= self.data.len() && self.highest <= last && self.received == last,
            "Enhanced packet set is incomplete"
        );
        ensure!(
            self.data[..last - 1].iter().all(|packet| packet
                .as_ref()
                .is_some_and(|p| p.len() == self.packet_bytes)),
            "short Enhanced image packet before the final packet"
        );
        Ok(())
    }
}

fn open_output(path: &Path) -> Result<File> {
    OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path)
        .with_context(|| format!("create {}", path.display()))
}

fn write_json(path: &Path, value: &impl serde::Serialize) -> Result<()> {
    let mut file = BufWriter::new(open_output(path)?);
    serde_json::to_writer_pretty(&mut file, value)?;
    file.write_all(b"\n")?;
    file.flush()?;
    Ok(())
}

fn stream_parameters<T: Transport>(session: &mut Session<'_, T>) -> Result<(usize, u32)> {
    let maximum = session.read_register(0xf83a006c)?;
    let speed = session.io.path_speed()?;
    ensure!(
        speed <= 5 && maximum >> 24 <= 5,
        "unrecognized FireWire speed"
    );
    let speed = speed.min(maximum >> 24).min(2);
    let packet_bytes = (1024u32 << speed).min(maximum & 0x00ff_fffc) as usize;
    ensure!(
        packet_bytes >= 2048,
        "Enhanced stream needs a negotiated packet size of at least 2048 bytes"
    );
    Ok((packet_bytes, speed))
}

fn receive_packet<T: Transport>(
    session: &mut Session<'_, T>,
    packets: &mut Packets,
    wire: &mut impl Write,
    index: &mut impl Write,
    offset: &mut usize,
    timeout_ms: u32,
) -> Result<bool> {
    ensure!(!cancelled(), "Enhanced capture cancelled");
    session.check_generation()?;
    let Some(packet) = session.io.rx_next(packets.packet_bytes, timeout_ms)? else {
        return Ok(false);
    };
    ensure!(
        packet.meta.generation == session.generation
            && packet.meta.length as usize == packet.payload.len(),
        "stale or invalid Enhanced DMA packet metadata"
    );
    packets.consumed_slots = packets.consumed_slots.max(packet.meta.slot as usize + 1);
    wire.write_all(&packet.payload)?;
    serde_json::to_writer(&mut *index, &json!({"offset":offset,"meta":packet.meta}))?;
    index.write_all(b"\n")?;
    *offset += packet.payload.len();
    packets.push(packet.payload)?;
    Ok(true)
}

fn transfer<T: Transport>(
    session: &mut Session<'_, T>,
    caps: Capabilities,
    device: &Device,
    iso: Option<u32>,
    output: &Path,
    timeouts: Timeouts,
    mut emit: impl FnMut(Value),
) -> Result<CapturedFrame> {
    let (width, height, sample_bytes) = session.connect(device, caps, iso)?;
    let (packet_bytes, speed) = stream_parameters(session)?;
    let image_capacity = (width * (height + 8) * sample_bytes).div_ceil(packet_bytes - 4);
    // One finite buffer per still image. Margin leaves space for dummy/EOS
    // traffic and bounded duplicate delivery, independently of the RAW limit.
    let slots = image_capacity + 256;
    ensure!(slots <= 100_000, "Enhanced receive slot limit exceeded");
    let mut packets = Packets::new(image_capacity, packet_bytes);
    let mut wire =
        BufWriter::with_capacity(1024 * 1024, open_output(&output.join("iso-full.bin"))?);
    let mut index = BufWriter::new(open_output(&output.join("packets.jsonl"))?);
    let mut offset = 0;
    let before = session.read_register(COUNTER)?;
    let mut last_status = enhanced::read_status(session, caps)?;
    let pending_before = last_status.pending;
    session.begin(caps, packet_bytes, slots, speed)?;
    emit(
        json!({"event":"armed","device":device.device,"output":output,"capture_protocol":"enhanced","external_trigger_required":true}),
    );

    let mut deadline = timeouts.shutter.map(|wait| Instant::now() + wait);
    // Use the first accepted image packet as the host receipt time, not when
    // save/IIQ encoding completes; retransmission can supply the first packet.
    let mut captured_at = None;
    let mut on_first_data = |packets_seen: usize| -> Result<()> {
        if packets_seen != 0 && captured_at.is_none() {
            let ms = u64::try_from(std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)?.as_millis())?;
            captured_at = Some(ms);
            emit(json!({"event":"receiving","output":output,"capture_protocol":"enhanced","captured_at_unix_ms":ms}));
        }
        Ok(())
    };
    let mut next_status = Instant::now();
    let mut last = None;
    let mut drain_deadline = None;
    loop {
        ensure!(deadline.is_none_or(|end| Instant::now() < end), "Enhanced capture timed out before all image packets arrived (received {}, expected {last:?})", packets.received);
        let first = packets.received == 0;
        receive_packet(
            session,
            &mut packets,
            &mut wire,
            &mut index,
            &mut offset,
            50,
        )?;
        if first && packets.received > 0 {
            deadline.get_or_insert_with(|| Instant::now() + timeouts.readout);
            on_first_data(packets.received)?;
        }
        if last.is_none() && Instant::now() >= next_status {
            next_status = Instant::now() + Duration::from_millis(100);
            last_status = enhanced::read_status(session, caps)?;
            if last_status.phase == TransferPhase::Complete30 {
                session.io.rx_flush()?;
                if packets.received > 0 || session.read_register(COUNTER)? != before {
                    let final_packet = session.read_register(enhanced::LAST_FRAME)? as usize;
                    ensure!(
                        final_packet > 0 && final_packet <= image_capacity,
                        "invalid Enhanced last packet number {final_packet}"
                    );
                    last = Some(final_packet);
                    drain_deadline = Some(Instant::now() + Duration::from_millis(200));
                }
            }
        }
        if let Some(last_packet) = last {
            ensure!(
                packets.highest <= last_packet,
                "reported Enhanced last packet precedes received image data"
            );
            if packets.received == last_packet
                || drain_deadline.is_some_and(|end| Instant::now() >= end)
            {
                break;
            }
            // Short image streams may end before the next batched interrupt.
            session.io.rx_flush()?;
        }
    }
    enhanced::stop_end_of_stream(session, caps, true)?;
    session.eos_stopped = true;

    let last_packet = last.context("missing Enhanced completion")?;
    let missing = packets.missing(last_packet);
    if !missing.is_empty() {
        ensure!(
            caps.primary & (1 << 25) != 0,
            "{} image packets missing and retransmission is unavailable",
            missing.len()
        );
        // A finite cdev queue retains reserved slots after the first pass.
        // Leave space for dummy/repeated frames as well as the requested packets.
        ensure!(
            missing.len() <= 1000
                && missing.len() * 2 + 8 <= slots.saturating_sub(packets.consumed_slots),
            "insufficient queued slots for {} Enhanced retransmissions",
            missing.len()
        );
        for &sequence in &missing {
            ensure!(!cancelled(), "Enhanced retransmission cancelled");
            session.write_register(0xf8380010, 0x84000000 | sequence as u32)?;
            let ack = session.read_register(0xf8380014)?;
            ensure!(
                ack == 0,
                "Enhanced retransmission {sequence} failed with ACK {ack:#x}"
            );
        }
        let retry_deadline = Instant::now() + Duration::from_secs(3);
        while packets.received < last_packet {
            ensure!(
                Instant::now() < retry_deadline,
                "Enhanced retransmission timed out"
            );
            session.io.rx_flush()?;
            receive_packet(
                session,
                &mut packets,
                &mut wire,
                &mut index,
                &mut offset,
                50,
            )?;
            on_first_data(packets.received)?;
            ensure!(
                packets.highest <= last_packet,
                "retransmission supplied packet outside completed frame"
            );
        }
    }
    packets.check_completed(last_packet)?;
    wire.flush()?;
    index.flush()?;
    let request = enhanced::image_info_request(session, caps, MAX_INFO_BYTES as u32, cancelled)?;
    let mut tags = Vec::new();
    if request.reported_bytes > 0 {
        let encoder = calibration::LinuxDownloadEncoder::new(speed.min(1) as u8, 512)?;
        let dla = device.base("DLACSR")?;
        let info = calibration::download_payload(
            session.io,
            dla,
            1u64 << 32,
            request.dla_command,
            request.reported_bytes as usize,
            Duration::from_secs(10),
            &encoder,
            cancelled,
            |_, _, _, _| {},
        )?;
        enhanced::validate_image_info_payload(request, &info)?;
        open_output(&output.join("image-info.bin"))?.write_all(&info)?;
        tags = enhanced::parse_image_info(&info)?;
        write_json(&output.join("image-info.json"), &tags)?;
    }
    let counter_after = session.read_register(COUNTER)?;
    ensure!(
        counter_after != before || pending_before != 0,
        "image counter unchanged and no pending photograph was reported before transfer"
    );

    let mut metadata = json!({
        "captured_at_unix_ms":captured_at.context("no first Enhanced image packet")?,
        "captured_at_source":"host receipt of first accepted image packet; not physical shutter edge",
        "capture_protocol":"enhanced", "model":device.model, "model_id":device.model_id,
        "provider":device.provider, "serial":device.serial, "guid":device.guid,
        "sensor_width":width, "sensor_height":height, "bytes_per_sample":sample_bytes,
        "packet_bytes":packet_bytes, "last_packet":last_packet, "transport_status":last_status,
        "retransmitted_packets":missing.len(), "counter_before":before, "counter_after":counter_after,
        "pending_before":pending_before, "image_info_bytes":request.reported_bytes,
        "image_info_format":scalar_tag(&tags, 0x10e), "requested_iso":iso,
        "calibration_applied":false, "hardware_validated":false,
    });
    if let Ok(zone) = std::env::var("PHASEONE_EXIF_TIMEZONE") {
        metadata["captured_at_timezone"] = json!(zone);
    }
    Ok(CapturedFrame {
        packets,
        last_packet,
        width,
        height,
        sample_bytes,
        tags,
        metadata,
    })
}

fn save_frame(mut frame: CapturedFrame, output: &Path) -> Result<Value> {
    let body = "enhanced-image.bin";
    let body_path = output.join(body);
    let body_bytes = frame
        .packets
        .finish(frame.last_packet, BufWriter::new(open_output(&body_path)?))?;
    let sensor_bytes = frame.width * frame.height * 2;
    let plain_mosaic = frame.sample_bytes == 2
        && scalar_tag(&frame.tags, 0x10e) == Some(0)
        && scalar_tag(&frame.tags, 0x108) == Some(frame.width as u32)
        && scalar_tag(&frame.tags, 0x109) == Some(frame.height as u32)
        && sensor_bytes.div_ceil(frame.packets.packet_bytes - 4) == frame.last_packet
        && body_bytes >= sensor_bytes;
    let sensor_file = if plain_mosaic {
        let sensor_file = "sensor-u16le.bin";
        let mut raw = BufWriter::new(open_output(&output.join(sensor_file))?);
        let mut remaining = sensor_bytes;
        let mut swapped = Vec::with_capacity(frame.packets.packet_bytes - 4);
        for packet in frame.packets.data[..frame.last_packet].iter().flatten() {
            let used = remaining.min(packet.len() - 4);
            swapped.clear();
            swapped.extend_from_slice(&packet[4..4 + used]);
            for sample in swapped.chunks_exact_mut(2) {
                sample.swap(0, 1);
            }
            raw.write_all(&swapped)?;
            remaining -= used;
        }
        raw.flush()?;
        Some(sensor_file)
    } else {
        None
    };
    let mut iiq_file = None;
    if frame.tags.is_empty() {
        frame.metadata["iiq_error"] = json!("no per-image IIB; transfer preserved without an IIQ");
    }
    if !frame.tags.is_empty() {
        let name = "capture.IIQ";
        let iiq_result = (|| -> Result<()> {
            ensure!(
                scalar_tag(&frame.tags, 0x108) == Some(frame.width as u32)
                    && scalar_tag(&frame.tags, 0x109) == Some(frame.height as u32),
                "IIB sensor geometry disagrees with the capture"
            );
            crate::enhanced_iiq::write(&frame.tags, &body_path, &output.join(name))
        })();
        match iiq_result {
            Ok(()) => iiq_file = Some(name),
            Err(error) => frame.metadata["iiq_error"] = json!(format!("{error:#}")),
        }
    }
    frame.metadata["transport_body"] = json!(body);
    frame.metadata["transport_body_bytes"] = json!(body_bytes);
    frame.metadata["raw_file"] = json!(sensor_file);
    frame.metadata["iiq_file"] = json!(iiq_file);
    frame.metadata["renderable"] = json!(false);
    write_json(&output.join("enhanced-frame.json"), &frame.metadata)?;
    let folder = output.canonicalize()?;
    Ok(
        json!({"event":"complete","capture_protocol":"enhanced","output":output,"transport_complete":true,
             "frame_metadata":folder.join("enhanced-frame.json"),"raw_file":sensor_file,
             "captured_at_unix_ms":frame.metadata["captured_at_unix_ms"],"iiq_error":frame.metadata["iiq_error"],
             "iiq_file":iiq_file.map(|name|folder.join(name)),"renderable":false}),
    )
}

fn scalar_tag(tags: &[ImageInfoTag], id: u16) -> Option<u32> {
    let tag = tags.iter().find(|t| t.id == id)?;
    match (tag.effective_element_size, tag.big_endian_value.as_slice()) {
        (1, [byte]) => Some(u32::from(*byte)),
        (2, bytes) => Some(u32::from(u16::from_be_bytes(bytes.try_into().ok()?))),
        (4, bytes) => Some(u32::from_be_bytes(bytes.try_into().ok()?)),
        _ => None,
    }
}

pub fn capture<T: Transport>(
    io: &mut T,
    device: &Device,
    iso: Option<u32>,
    output: &Path,
    timeout: Duration,
    emit: impl FnMut(Value),
) -> Result<Value> {
    capture_frame(
        io,
        device,
        iso,
        output,
        Timeouts {
            shutter: Some(timeout),
            readout: timeout,
        },
        emit,
    )
}

fn capture_frame<T: Transport>(
    io: &mut T,
    device: &Device,
    iso: Option<u32>,
    output: &Path,
    timeouts: Timeouts,
    emit: impl FnMut(Value),
) -> Result<Value> {
    ensure!(
        is_enhanced(device),
        "device did not report the Phase One Enhanced protocol"
    );
    ensure!(
        timeouts.readout >= Duration::from_secs(1) && timeouts.readout <= Duration::from_secs(900),
        "Enhanced timeout must be 1..900 seconds"
    );
    let bases = capture_bases(device)?;
    let mut session = Session {
        io,
        generation: device.generation,
        bases,
        clock: Instant::now(),
        connection: ConnectionReceipt::default(),
        saved_iso: None,
        shutter_attempted: false,
        receiver_attempted: false,
        channel_attempted: false,
        begin_attempted: false,
        eos_stopped: false,
    };
    let caps = Capabilities {
        primary: session.read_register(0xf83a0044)?,
        secondary: session.read_register(0xf83a0048)?,
    };
    let group = enhanced::resolve_group4(&session.bases, caps)?;
    session.bases.insert(0x44, group);
    device.base("DLACSR")?;
    fs::create_dir_all(output)?;
    let mut report_file = open_output(&output.join("capture.json"))?;
    let acquired = transfer(&mut session, caps, device, iso, output, timeouts, emit);
    let transport_complete = acquired.is_ok();
    let cleanup = session.cleanup(caps, transport_complete);
    let result = acquired.and_then(|frame| save_frame(frame, output));
    let report = json!({"capture_protocol":"enhanced","complete":result.is_ok() && cleanup.is_ok(),
        "transport_complete":transport_complete,"cleanup_ok":cleanup.is_ok(),
        "error":result.as_ref().err().map(|e| format!("{e:#}")),
        "cleanup_error":cleanup.as_ref().err().map(|e| format!("{e:#}"))});
    serde_json::to_writer_pretty(&mut report_file, &report)?;
    report_file.write_all(b"\n")?;
    report_file.sync_all()?;
    match (result, cleanup) {
        (Ok(mut event), Ok(())) => {
            event["cleanup_ok"] = json!(true);
            Ok(event)
        }
        (Err(error), Ok(())) => {
            Err(error.context(format!("partial Enhanced records in {}", output.display())))
        }
        (_, Err(error)) => bail!("Enhanced capture requires cleanup: {report}; {error:#}"),
    }
}

pub fn listen<T: Transport>(
    io: &mut T,
    device: &Device,
    iso: Option<u32>,
    output: &Path,
    frame_timeout: Duration,
    max_frames: u64,
    rearm_delay: Duration,
    mut emit: impl FnMut(Value),
) -> Result<Value> {
    ensure!(
        rearm_delay <= Duration::from_secs(60),
        "rearm delay must be 0..60000 milliseconds"
    );
    ensure!(
        frame_timeout >= Duration::from_secs(1) && frame_timeout <= Duration::from_secs(900),
        "Enhanced timeout must be 1..900 seconds"
    );
    fs::create_dir_all(output)?;
    let mut report_file = open_output(&output.join("session.json"))?;
    let mut frames = 0;
    let mut failure = None;
    while !cancelled() && (max_frames == 0 || frames < max_frames) {
        let start = Instant::now();
        if !rearm_delay.is_zero() {
            emit(
                json!({"event":"rearm_delay","continuous":true,"after_sequence":frames,"initial_arm":frames==0,
                "capture_protocol":"enhanced","remaining_ms":rearm_delay.as_millis() as u64}),
            );
        }
        while !cancelled() && start.elapsed() < rearm_delay {
            thread::sleep(
                rearm_delay
                    .saturating_sub(start.elapsed())
                    .min(Duration::from_millis(50)),
            );
        }
        if cancelled() {
            break;
        }
        let sequence = frames + 1;
        let path = output.join(format!("frame-{sequence:06}"));
        let result = capture_frame(
            io,
            device,
            iso,
            &path,
            Timeouts {
                shutter: None,
                readout: frame_timeout,
            },
            |mut event| {
                event["continuous"] = json!(true);
                event["sequence"] = json!(sequence);
                emit(event);
            },
        );
        match result {
            Ok(mut event) => {
                frames += 1;
                event["event"] = json!("frame_complete");
                event["continuous"] = json!(true);
                event["sequence"] = json!(sequence);
                emit(event);
            }
            Err(error) => {
                // Only suppress a cancellation when per-frame cleanup succeeded.
                let report = fs::read(path.join("capture.json"))
                    .ok()
                    .and_then(|bytes| serde_json::from_slice::<Value>(&bytes).ok());
                if !cancelled() || report.is_none_or(|value| value["cleanup_ok"] != true) {
                    failure = Some(format!("{error:#}"));
                }
                break;
            }
        }
    }
    let report = json!({"event":"stopped","capture_protocol":"enhanced","continuous":true,
        "frames":frames,"cancelled":cancelled(),"error":failure});
    serde_json::to_writer_pretty(&mut report_file, &report)?;
    report_file.write_all(b"\n")?;
    report_file.sync_all()?;
    if let Some(error) = failure {
        bail!("{error}");
    }
    Ok(report)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{
        rom::Rom,
        transport::{AsyncMeta, AsyncPacket, AsyncRegion, Packet, PacketMeta},
    };
    use std::sync::atomic::{AtomicUsize, Ordering};

    const CS: u64 = 0xffff_f000_3000;
    const TS: u64 = 0xffff_f000_1000;
    const IS: u64 = 0xffff_f000_2000;
    const EM: u64 = 0xffff_f000_1100;
    const DLA: u64 = 0xffff_f000_4000;
    const ASYNC: u64 = 1 << 32;

    fn iib() -> Vec<u8> {
        let mut bytes = vec![0, 1, 0, 7];
        for (tag, value) in [
            (0x108u16, 64u32),
            (0x109, 32),
            (0x10a, 0),
            (0x10b, 0),
            (0x10c, 64),
            (0x10d, 32),
            (0x10e, 0),
        ] {
            bytes.extend_from_slice(&tag.to_be_bytes());
            bytes.extend_from_slice(&4u16.to_be_bytes());
            bytes.extend_from_slice(&4u32.to_be_bytes());
            bytes.extend_from_slice(&value.to_be_bytes());
        }
        bytes
    }

    #[derive(Debug, PartialEq)]
    enum Action {
        Write(u64, u32),
        HostStarted,
        HostQuiesced,
        HostReleased,
        Dla,
        DlaReleased,
    }

    #[derive(Default)]
    struct Mock {
        actions: Vec<Action>,
        taken: u32,
        lost_second: bool,
        resent: bool,
        reset_on_image: bool,
        no_iib: bool,
        info_pending: bool,
    }

    impl Transport for Mock {
        fn rom(&mut self) -> Result<Vec<u32>> {
            bail!("ROM not needed for mock")
        }
        fn generation(&self) -> u32 {
            if self.reset_on_image && self.taken > 0 {
                8
            } else {
                7
            }
        }
        fn read(&mut self, address: u64) -> Result<u32> {
            match address {
                a if a == CS + 0x44 => Ok((1 << 23) | (1 << 25)),
                a if a == CS + 0x48 => Ok((1 << 8) | (1 << 7)),
                a if a == CS + 4 => Ok(64),
                a if a == CS + 8 => Ok(32),
                a if a == CS + 0x38 => Ok(0x4000),
                a if a == CS + 0x6c => Ok(0x02001000),
                a if a == CS + 0x60 => Ok(if self.taken > 0 { 31 } else { 30 }),
                a if a == EM + 8 => Ok(if self.taken > 0 { 0x1030 } else { 0 }),
                a if a == EM + 0x10 => Ok(if self.no_iib { 0 } else { iib().len() as u32 }),
                a if a == EM + 0x18 => Ok(2),
                a if a == TS + 8 || a == TS || a == TS + 0x14 || a == DLA + 0x18 => Ok(0),
                a => bail!("unexpected read {a:#x}"),
            }
        }
        fn write(&mut self, address: u64, value: u32) -> Result<()> {
            assert_eq!(self.generation(), 7);
            self.actions.push(Action::Write(address, value));
            if address == TS + 0x10 {
                assert_eq!(value, 0x84000002);
                self.resent = true;
            }
            Ok(())
        }
        fn rx_start(&mut self, stride: u32, slots: u32, speed: u32) -> Result<u32> {
            assert_eq!((stride, slots, speed), (4096, 258, 2));
            self.actions.push(Action::HostStarted);
            Ok(6)
        }
        fn rx_next(&mut self, _: usize, timeout_ms: u32) -> Result<Option<Packet>> {
            let sequence = self.taken + 1;
            if sequence > 2 || (self.lost_second && sequence == 2 && !self.resent) {
                thread::sleep(Duration::from_millis(u64::from(timeout_ms)));
                return Ok(None);
            }
            let mut payload = vec![0x40, 0, 0, sequence as u8];
            payload.resize(if sequence == 1 { 4096 } else { 8 }, 0x12);
            payload[4..6].copy_from_slice(&[0x12, sequence as u8]);
            self.taken += 1;
            Ok(Some(Packet {
                meta: PacketMeta {
                    generation: 7,
                    slot: sequence - 1,
                    length: payload.len() as u32,
                    ..Default::default()
                },
                payload,
            }))
        }
        fn rx_quiesce(&mut self) -> Result<()> {
            self.actions.push(Action::HostQuiesced);
            Ok(())
        }
        fn rx_stop(&mut self) -> Result<()> {
            self.actions.push(Action::HostReleased);
            Ok(())
        }
        fn async_start(&mut self, offset: u64, length: u32) -> Result<AsyncRegion> {
            assert_eq!((offset, length), (ASYNC, 0xfffc));
            Ok(AsyncRegion {
                offset,
                length,
                local_node_id: 0xffc0,
            })
        }
        fn write_block(&mut self, address: u64, data: &[u8]) -> Result<()> {
            assert_eq!(address, DLA);
            assert_eq!(&data[8..12], &[0x01, 0x70, 0xff, 0xfc]);
            assert_eq!(&data[12..16], &[0x28, 0x20, 0, 1]);
            assert_eq!(&data[16..20], &[0, 1, 0, iib().len() as u8]);
            self.actions.push(Action::Dla);
            self.info_pending = true;
            Ok(())
        }
        fn async_next(&mut self, _: usize, _: u32) -> Result<Option<AsyncPacket>> {
            Ok(std::mem::take(&mut self.info_pending).then(|| AsyncPacket {
                meta: AsyncMeta {
                    offset: ASYNC,
                    length: iib().len() as u32,
                    generation: 7,
                    ..Default::default()
                },
                payload: iib(),
            }))
        }
        fn async_stop(&mut self) -> Result<()> {
            self.actions.push(Action::DlaReleased);
            Ok(())
        }
    }

    fn back() -> Device {
        let rom = Rom::from_wire(include!("../fixtures/h25-cc001193-rom.rs")).unwrap();
        let mut device = Device::identify("offline-enhanced", rom, 7).unwrap();
        device.model = "P45".into();
        device.model_id = Some(0x54);
        device.capture_protocol = Some("enhanced");
        device.csr_bases = [("TSCSR", TS), ("ISCSR", IS), ("CSCSR", CS), ("DLACSR", DLA)]
            .into_iter()
            .map(|(name, base)| (name.to_owned(), base))
            .collect();
        device
    }

    #[test]
    fn ui_candidate_uses_live_capabilities_not_a_model_name() {
        let mut d = back();
        d.model = "unfamiliar display label".into();
        let (pri, sec) = (1 << 23, (1 << 8) | (1 << 7));
        assert!(check_ui_candidate(&d, pri, sec, 0x4000).is_ok());
        assert!(!d.supported, "never broaden the legacy hardware support flag");
        for (c44, c48, cs38) in [(0,sec,0x4000), (pri,1 << 7,0x4000),
                                  (pri,1 << 8,0x4000), (pri,sec,0x4040), (pri,sec,0)] {
            assert!(check_ui_candidate(&d,c44,c48,cs38).is_err());
        }
        d.provider="leaf-sbp2".into();
        assert!(check_ui_candidate(&d,pri,sec,0x4000).is_err());
        d.provider="phase-one-csr".into();
        d.csr_bases.remove("DLACSR");
        assert!(check_ui_candidate(&d,pri,sec,0x4000).is_err());
    }

    #[test]
    fn no_iib_does_not_make_or_publish_a_spurious_raw_or_iiq() {
        let folder = output();
        let mut io = Mock { no_iib:true, ..Default::default() };
        let result = capture(&mut io, &back(), None, &folder, Duration::from_secs(2), |_| {}).unwrap();
        assert_eq!(result["transport_complete"], true);
        assert_eq!(result["renderable"], false);
        assert!(result["iiq_file"].is_null() && result["raw_file"].is_null());
        assert!(result["iiq_error"].as_str().unwrap().contains("no per-image IIB"));
        assert!(result["captured_at_unix_ms"].as_u64().unwrap() > 0);
        assert!(folder.join("enhanced-image.bin").is_file());
        assert!(!folder.join("capture.IIQ").exists());
        fs::remove_dir_all(folder).unwrap();
    }

    #[test]
    fn recovery_rejects_live_enhanced_mode_even_with_a_legacy_model_id() {
        let mut d = back();
        d.model_id = Some(0x50);
        d.capture_protocol = None; // Identity-only discovery deliberately omits it.
        let mut io = Mock::default();
        assert!(crate::device::check_recovery_protocol(&mut io, &d, &d.guid)
            .unwrap_err().to_string().contains("Enhanced"));
        assert!(io.actions.is_empty());
    }

    fn output() -> std::path::PathBuf {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        std::env::temp_dir().join(format!(
            "digiback-enhanced-test-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ))
    }

    #[test]
    fn captures_locally_and_finishes_in_evidenced_order() {
        let output = output();
        let mut io = Mock::default();
        let mut events = Vec::new();
        let result = capture(
            &mut io,
            &back(),
            None,
            &output,
            Duration::from_secs(2),
            |event| events.push(event),
        )
        .unwrap();
        assert_eq!(result["transport_complete"], true);
        assert_eq!(result["renderable"], false);
        assert_eq!(events[0]["event"], "armed");
        assert_eq!(events[1]["event"], "receiving");
        let receipt = events[1]["captured_at_unix_ms"].as_u64().unwrap();
        assert!(receipt > 0);
        assert_eq!(result["captured_at_unix_ms"], receipt);
        let meta_path = Path::new(result["frame_metadata"].as_str().unwrap());
        assert!(meta_path.is_absolute());
        let meta: Value = serde_json::from_slice(&fs::read(meta_path).unwrap()).unwrap();
        assert_eq!(meta["captured_at_unix_ms"], receipt);
        assert_eq!(meta["sensor_width"], 64);
        assert_eq!(meta["sensor_height"], 32);
        assert!(result["iiq_error"].is_null());
        assert_eq!(fs::read(output.join("image-info.bin")).unwrap(), iib());
        assert_eq!(
            &fs::read(output.join("capture.IIQ")).unwrap()[..4],
            b"II*\0"
        );
        let raw = fs::read(output.join("sensor-u16le.bin")).unwrap();
        assert_eq!(raw.len(), 4096);
        assert_eq!(&raw[..2], &[1, 0x12]);
        assert_eq!(&raw[4092..4094], &[2, 0x12]);
        use Action::*;
        assert_eq!(
            io.actions,
            [
                Write(EM + 0x24, 1),
                Write(EM, 0x400),
                Write(EM + 0x30, 1),
                HostStarted,
                Write(TS, 4096),
                Write(TS + 4, 0x20006),
                Write(EM + 0x14, 0x44c),
                Write(EM + 4, 0x10),
                Write(EM + 0x20, 1),
                Dla,
                DlaReleased,
                HostQuiesced,
                Write(EM + 4, 0x20),
                Write(TS, 0),
                Write(TS + 4, 0xff),
                HostReleased,
                Write(EM + 0x30, 0),
            ]
        );
        fs::remove_dir_all(output).unwrap();
    }

    #[test]
    fn retransmits_only_the_missing_sequence() {
        let output = output();
        let mut io = Mock {
            lost_second: true,
            ..Default::default()
        };
        capture(
            &mut io,
            &back(),
            None,
            &output,
            Duration::from_secs(2),
            |_| {},
        )
        .unwrap();
        assert_eq!(
            io.actions
                .iter()
                .filter(|action| **action == Action::Write(TS + 0x10, 0x84000002))
                .count(),
            1
        );
        let meta: Value =
            serde_json::from_slice(&fs::read(output.join("enhanced-frame.json")).unwrap()).unwrap();
        assert_eq!(meta["retransmitted_packets"], 1);
        fs::remove_dir_all(output).unwrap();
    }

    #[test]
    fn generation_change_prevents_stale_device_writes_but_releases_host() {
        let output = output();
        let mut io = Mock {
            reset_on_image: true,
            ..Default::default()
        };
        assert!(capture(
            &mut io,
            &back(),
            None,
            &output,
            Duration::from_secs(2),
            |_| {}
        )
        .is_err());
        assert_eq!(io.actions.last(), Some(&Action::HostReleased));
        assert!(!io.actions.contains(&Action::Write(EM + 4, 0x20)));
        assert!(!output.join("enhanced-frame.json").exists());
        fs::remove_dir_all(output).unwrap();
    }

    #[test]
    fn listener_reports_the_first_enhanced_frame_and_stops_at_limit() {
        let output = output();
        let mut io = Mock::default();
        let mut events = Vec::new();
        let report = listen(
            &mut io,
            &back(),
            None,
            &output,
            Duration::from_secs(2),
            1,
            Duration::ZERO,
            |event| events.push(event),
        )
        .unwrap();
        assert_eq!(report["frames"], 1);
        assert_eq!(events.last().unwrap()["event"], "frame_complete");
        assert!(output.join("frame-000001/capture.IIQ").is_file());
        fs::remove_dir_all(output).unwrap();
    }
}
