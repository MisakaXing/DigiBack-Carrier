//! Offline Phase One P25 file decoding, independent of IEEE 1394 capture.
//! Compressed-row interpretation is cross-checked against LibRaw 0.21.5.
use anyhow::{Context, Result, bail, ensure};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::{
    collections::BTreeMap,
    fs::{self, File},
    io::{BufWriter, Read, Write},
    path::Path,
};

const MODEL: u32 = 0x52;
const SENSOR: (usize, usize) = (4134, 5488);
const MAX_FILE_BYTES: u64 = 96 * 1024 * 1024;
const BASE: usize = 8;

struct Directory<'a>(BTreeMap<u32, &'a [u8]>);

fn field(data: &[u8], at: usize, size: usize) -> Result<&[u8]> {
    let end = at.checked_add(size).context("IIQ offset overflow")?;
    data.get(at..end).context("IIQ field outside file")
}

fn number(bytes: &[u8]) -> u32 {
    u32::from_le_bytes(bytes.try_into().expect("a checked four-byte field"))
}

impl<'a> Directory<'a> {
    fn parse(data: &'a [u8]) -> Result<Self> {
        ensure!(
            data.starts_with(b"II*\0") && field(data, BASE, 8)? == b"IIIICwaR",
            "expected little-endian Phase One IIQ, possibly named .TIF"
        );
        let start = BASE + number(field(data, BASE + 8, 4)?) as usize;
        let count = number(field(data, start, 4)?) as usize;
        ensure!((1..=4096).contains(&count), "invalid IIQ directory length");
        let mut entries = BTreeMap::new();
        for entry in field(data, start + 8, count * 16)?.chunks_exact(16) {
            let tag = number(&entry[..4]);
            let size = number(&entry[8..12]) as usize;
            let value = if size > 4 {
                field(data, BASE + number(&entry[12..]) as usize, size)?
            } else {
                &entry[12..12 + size]
            };
            ensure!(
                entries.insert(tag, value).is_none(),
                "duplicate IIQ tag {tag:#x}"
            );
        }
        Ok(Self(entries))
    }

    fn get(&self, tag: u32) -> Result<&'a [u8]> {
        self.0
            .get(&tag)
            .copied()
            .with_context(|| format!("missing IIQ tag {tag:#x}"))
    }

    fn scalar(&self, tag: u32) -> Result<u32> {
        let bytes = self.get(tag)?;
        ensure!(bytes.len() == 4, "invalid scalar for IIQ tag {tag:#x}");
        Ok(number(bytes))
    }

    fn floats<const N: usize>(&self, tag: u32) -> Result<[f32; N]> {
        let bytes = self.get(tag)?;
        ensure!(bytes.len() == N * 4, "invalid array for IIQ tag {tag:#x}");
        let values = std::array::from_fn(|i| f32::from_bits(number(&bytes[i * 4..i * 4 + 4])));
        ensure!(
            values.iter().all(|v| v.is_finite()),
            "nonfinite IIQ tag {tag:#x}"
        );
        Ok(values)
    }
}

struct RowBits<'a> {
    words: std::slice::ChunksExact<'a, u8>,
    pending: u64,
    bits: u32,
}

impl<'a> RowBits<'a> {
    fn new(row: &'a [u8]) -> Self {
        Self {
            words: row.chunks_exact(4),
            pending: 0,
            bits: 0,
        }
    }

    fn take(&mut self, count: u32) -> Result<u32> {
        if self.bits < count {
            let next = self.words.next().context("truncated IIQ compressed row")?;
            self.pending = (self.pending << 32) | u64::from(number(next));
            self.bits += 32;
        }
        self.bits -= count;
        Ok(((self.pending >> self.bits) & ((1u64 << count) - 1)) as u32)
    }

    fn width_code(&mut self, previous: u32) -> Result<u32> {
        const WIDTHS: [[u32; 2]; 5] = [[8, 7], [6, 9], [11, 10], [5, 12], [14, 13]];
        let mut zeroes = 0;
        while zeroes < WIDTHS.len() && self.take(1)? == 0 {
            zeroes += 1;
        }
        if zeroes == 0 {
            ensure!(
                previous != 0,
                "compressed row reuses an undefined predictor width"
            );
            Ok(previous)
        } else {
            Ok(WIDTHS[zeroes - 1][self.take(1)? as usize])
        }
    }
}

fn decode_row(encoded: &[u8], pixels: &mut [u16], smart: bool) -> Result<()> {
    let mut bits = RowBits::new(encoded);
    let mut widths = [0, 0];
    let mut predictors = [0i32, 0];
    let grouped = pixels.len() / 8 * 8;
    for (column, pixel) in pixels.iter_mut().enumerate() {
        if column == grouped {
            widths = [14, 14];
        } else if column < grouped && column % 8 == 0 {
            for width in &mut widths {
                *width = bits.width_code(*width)?;
            }
        }
        let parity = column % 2;
        let width = widths[parity];
        let value = if width == 14 {
            bits.take(16)? as i32
        } else {
            predictors[parity] + bits.take(width)? as i32 + 1 - (1 << (width - 1))
        };
        ensure!(
            (0..16384).contains(&value),
            "P25 predictor outside 14-bit sample range"
        );
        predictors[parity] = value;
        let expanded = if smart && value < 256 {
            // IIQ-S expands its low codes before restoring the 16-bit ADU scale.
            (f64::from(value * value) / 3.969).round() as u16
        } else {
            value as u16
        };
        *pixel = expanded.wrapping_mul(4);
    }
    Ok(())
}

fn write_body(tags: &Directory<'_>, output: &Path, format: u32) -> Result<String> {
    let (width, height) = SENSOR;
    let payload = tags.get(0x10f)?;
    let mut out = BufWriter::new(File::create(output)?);
    let mut digest = Sha256::new();
    match format {
        0 => {
            let samples = field(payload, 0, width * height * 2)?;
            ensure!(
                payload.len() - samples.len() < 4096,
                "excess uncompressed IIQ payload"
            );
            out.write_all(samples)?;
            digest.update(samples);
        }
        3 | 5 => {
            let table = tags.get(0x21c)?;
            ensure!(
                table.len() == height * 4,
                "invalid P25 compressed row directory"
            );
            let mut offsets: Vec<_> = table.chunks_exact(4).map(|b| number(b) as usize).collect();
            ensure!(
                offsets.first() == Some(&0),
                "P25 first row offset is not zero"
            );
            offsets.push(payload.len());
            let mut pixels = vec![0; width];
            let mut row_bytes = vec![0; width * 2];
            for (row, pair) in offsets.windows(2).enumerate() {
                let [first, end] = [pair[0], pair[1]];
                ensure!(
                    first < end && end <= payload.len() && (end - first) % 4 == 0,
                    "invalid P25 row {row} offset"
                );
                decode_row(&payload[first..end], &mut pixels, format == 5)
                    .with_context(|| format!("decode P25 row {row}"))?;
                for (pixel, bytes) in pixels.iter().zip(row_bytes.chunks_exact_mut(2)) {
                    bytes.copy_from_slice(&pixel.to_le_bytes());
                }
                out.write_all(&row_bytes)?;
                digest.update(&row_bytes);
            }
        }
        _ => bail!("unsupported P25 IIQ encoding {format}"),
    }
    out.flush()?;
    Ok(format!("{:x}", digest.finalize()))
}

pub fn decode(input: &Path, output: &Path) -> Result<Value> {
    let mut data = Vec::new();
    File::open(input)?
        .take(MAX_FILE_BYTES + 1)
        .read_to_end(&mut data)?;
    ensure!(
        data.len() as u64 <= MAX_FILE_BYTES,
        "P25 file exceeds the decoder's size limit"
    );
    let tags = Directory::parse(&data)?;
    ensure!(
        tags.scalar(0x300)? == MODEL,
        "this file does not identify as Phase One P25 (0x52)"
    );
    let [width, height] = [tags.scalar(0x108)?, tags.scalar(0x109)?];
    ensure!(
        (width as usize, height as usize) == SENSOR,
        "unsupported P25 sensor area"
    );
    let crop = [
        tags.scalar(0x10a)?,
        tags.scalar(0x10b)?,
        tags.scalar(0x10c)?,
        tags.scalar(0x10d)?,
    ];
    ensure!(crop == [26, 21, 4096, 5456], "unverified P25 active area");
    let rotation = match tags.scalar(0x100)? {
        0 => 0,
        1 => 90,
        2 => 270,
        3 => 180,
        _ => bail!("unknown P25 orientation"),
    };
    let serial_bytes = tags.get(0x102)?;
    let serial = std::str::from_utf8(serial_bytes.split(|b| *b == 0).next().unwrap_or_default())?;
    ensure!(
        !serial.is_empty()
            && serial.len() <= 16
            && serial.bytes().all(|b| b.is_ascii_alphanumeric()),
        "invalid P25 body serial"
    );
    let encoding = tags.scalar(0x10e)?;
    ensure!(
        matches!(encoding, 0 | 3 | 5),
        "unsupported P25 IIQ encoding {encoding}"
    );
    let shot = tags.floats::<3>(0x107)?;
    ensure!(
        shot.iter().all(|v| *v > 0. && *v <= 32.),
        "invalid P25 as-shot white balance"
    );
    let matrix = tags.floats::<9>(0x106)?;
    let base_black = tags.0.get(&0x21d).map(|_| tags.scalar(0x21d)).transpose()?;
    ensure!(
        base_black.is_none_or(|v| v <= 65535),
        "invalid P25 file black level"
    );
    // Capture One treats 0x21f as the unsplit fallback when newer tables are absent.
    let row_black = match tags.0.get(&0x21f).filter(|_| {
        base_black.is_some() && ![0x223, 0x259, 0x25a].iter().any(|t| tags.0.contains_key(t))
    }) {
        Some(bytes) => {
            ensure!(bytes.len() == SENSOR.1 * 2, "invalid P25 row black table");
            Some(
                bytes
                    .chunks_exact(2)
                    .map(|b| i16::from_le_bytes([b[0], b[1]]))
                    .collect::<Vec<_>>(),
            )
        }
        None => None,
    };
    let software_gain = tags
        .0
        .get(&0x20c)
        .map(|_| tags.scalar(0x20c))
        .transpose()?
        .unwrap_or(1);
    ensure!(
        (1..=16).contains(&software_gain),
        "invalid P25 software gain"
    );
    let iso = tags.scalar(0x105)?;
    let count = tags.0.get(&0x113).map(|_| tags.scalar(0x113)).transpose()?;
    let calibration = tags.0.get(&0x110).copied().filter(|b| !b.is_empty());
    let calibration_digest = calibration.map(|b| format!("{:x}", Sha256::digest(b)));
    fs::create_dir(output).context("output must be a new directory")?;
    let result = (|| -> Result<Value> {
        let sensor_digest = write_body(&tags, &output.join("sensor-u16le.bin"), encoding)?;
        if let Some(blob) = calibration {
            fs::write(output.join("calibration.bin"), blob)?;
        }
        let metadata = json!({
            "model":"P25", "model_id":MODEL, "serial":serial, "file_make":"Phase One", "file_model":"P25",
            "raw_width":width, "raw_height":height, "factory_active_area":crop, "crop":crop,
            "cfa":"GBRG", "raw_file":"sensor-u16le.bin", "sensor_sha256":sensor_digest,
            "white_level":65532, "raw_black_domain":"sensor-native-unsubtracted", "p25_file_black_level":base_black,
            "p25_row_black_offsets":row_black,
            "color_matrix":matrix, "as_shot_wb":shot, "iso":iso, "software_gain":software_gain,
            "display_rotation_clockwise_degrees":rotation, "iiq_frame_counter":count, "iiq_encoding":encoding,
            "calibration_available":calibration.is_some(), "calibration_sha256":calibration_digest,
            "calibration_fullblob":calibration.map(|_| "calibration.bin"),
            "note":"Original P25 IIQ file decoded without black subtraction or per-pixel correction. No live FireWire capture.",
            "source_iiq_sha256":format!("{:x}", Sha256::digest(&data)),
        });
        serde_json::to_writer_pretty(File::create(output.join("meta.json"))?, &metadata)?;
        Ok(
            json!({"event":"p25-iiq-decoded","output":output,"model_id":MODEL,"serial":serial,
                  "encoding":encoding,"dimensions":[width,height],"sensor_sha256":sensor_digest,
                  "calibration_sha256":calibration_digest,"live_transport":false}),
        )
    })();
    if result.is_err() {
        for name in ["meta.json", "sensor-u16le.bin", "calibration.bin"] {
            let _ = fs::remove_file(output.join(name));
        }
        let _ = fs::remove_dir(output);
    }
    result
}
