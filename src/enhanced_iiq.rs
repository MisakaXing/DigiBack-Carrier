//! Package a complete Enhanced frame in the Phase One IIQ container.

use anyhow::{bail, ensure, Context, Result};
use phaseone_raw_backend::enhanced::ImageInfoTag;
use std::{
    collections::BTreeMap,
    fs::{self, File},
    io::{BufReader, BufWriter, Read, Write},
    path::Path,
};

const MAKER_BASE: u32 = 8;
const RAW_START: u32 = 20;
const RAW_TAG: u16 = 0x10f;
const ROW_OFFSETS: u16 = 0x21c;

fn scalar(tags: &BTreeMap<u16, &ImageInfoTag>, id: u16) -> Result<u32> {
    let tag = tags
        .get(&id)
        .with_context(|| format!("Enhanced frame is missing IIQ tag {id:#x}"))?;
    ensure!(
        tag.effective_element_size == 4 && tag.bytes == 4,
        "invalid Enhanced IIQ scalar tag {id:#x}"
    );
    Ok(u32::from_be_bytes(tag.big_endian_value[..].try_into()?))
}

fn validate_frame(tags: &BTreeMap<u16, &ImageInfoTag>, raw_bytes: u32) -> Result<()> {
    let width = scalar(tags, 0x108)?;
    let height = scalar(tags, 0x109)?;
    let left = scalar(tags, 0x10a)?;
    let top = scalar(tags, 0x10b)?;
    let active_width = scalar(tags, 0x10c)?;
    let active_height = scalar(tags, 0x10d)?;
    ensure!(
        active_width != 0
            && active_height != 0
            && left
                .checked_add(active_width)
                .is_some_and(|end| end <= width)
            && top
                .checked_add(active_height)
                .is_some_and(|end| end <= height),
        "invalid Enhanced IIQ active area"
    );

    let encoding = scalar(tags, 0x10e)?;
    match encoding {
        0 => {
            let sensor_bytes = u64::from(width)
                .checked_mul(u64::from(height))
                .and_then(|pixels| pixels.checked_mul(2))
                .context("Enhanced IIQ sensor size overflows")?;
            ensure!(
                u64::from(raw_bytes) >= sensor_bytes,
                "short Enhanced IIQ sensor data"
            );
        }
        3 | 5 | 6 => {
            let rows = tags
                .get(&ROW_OFFSETS)
                .context("Enhanced IIQ is missing the compressed row directory")?;
            ensure!(
                rows.effective_element_size == 4 && u64::from(rows.bytes) == u64::from(height) * 4,
                "invalid Enhanced IIQ compressed row directory size"
            );
            let mut offsets: Vec<_> = rows
                .big_endian_value
                .chunks_exact(4)
                .map(|bytes| u32::from_be_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]))
                .collect();
            // The P+ format 6 decoder bounds each row by its physical successor.
            // Preserve the recorded row order in the file for sensor reconstruction.
            if encoding == 6 {
                offsets.sort_unstable();
            } else {
                ensure!(
                    offsets.first() == Some(&0) && offsets.iter().all(|offset| offset % 4 == 0),
                    "invalid Enhanced IIQ compressed row alignment"
                );
            }
            offsets.push(raw_bytes);
            ensure!(
                offsets
                    .windows(2)
                    .all(|pair| pair[0].checked_add(4).is_some_and(|end| end <= pair[1])),
                "invalid Enhanced IIQ compressed row offsets"
            );
        }
        encoding => bail!("unsupported Enhanced IIQ encoding {encoding}"),
    }
    Ok(())
}

fn put_u32(output: &mut Vec<u8>, word: u32) {
    output.extend_from_slice(&word.to_le_bytes());
}

fn append_ifd(output: &mut Vec<u8>, entries: &[(u16, u16, u32, u32)]) {
    output.extend_from_slice(&(entries.len() as u16).to_le_bytes());
    for &(tag, kind, count, value_or_offset) in entries {
        output.extend_from_slice(&tag.to_le_bytes());
        output.extend_from_slice(&kind.to_le_bytes());
        put_u32(output, count);
        put_u32(output, value_or_offset);
    }
    put_u32(output, 0);
}

fn relative_offset(start: u32, appended: usize) -> Result<u32> {
    start
        .checked_add(u32::try_from(appended)?)
        .context("Enhanced IIQ exceeds the 32-bit TIFF offset range")
}

fn build_envelope(tags: &[ImageInfoTag], raw_bytes: u32) -> Result<([u8; 20], Vec<u8>)> {
    let mut by_id = BTreeMap::new();
    for tag in tags {
        ensure!(
            tag.bytes > 0
                && tag.big_endian_value.len() == tag.bytes as usize
                && tag.effective_element_size > 0
                && tag.bytes % tag.effective_element_size == 0,
            "invalid Enhanced IIQ metadata tag {:#x}",
            tag.id
        );
        ensure!(
            by_id.insert(tag.id, tag).is_none(),
            "duplicate Enhanced IIQ metadata tag {:#x}",
            tag.id
        );
    }
    validate_frame(&by_id, raw_bytes)?;

    // The transport supplies the raw block and length. Capture One writes this
    // maker entry directly, followed by the entries captured from the back.
    let mut directory = vec![[u32::from(RAW_TAG), 2, raw_bytes, RAW_START - MAKER_BASE]];
    let start = relative_offset(RAW_START, raw_bytes as usize)?;
    let mut trailer = vec![0; (4 - start % 4) as usize % 4];
    for tag in tags.iter().filter(|tag| tag.id != RAW_TAG) {
        let converted;
        let value = if matches!(tag.effective_element_size, 2 | 4 | 8) {
            converted = tag.little_endian_elements()?;
            &converted
        } else {
            &tag.big_endian_value
        };
        let value_or_offset = if tag.bytes <= 4 {
            let mut inline = [0; 4];
            inline[..value.len()].copy_from_slice(value);
            u32::from_le_bytes(inline)
        } else {
            let at = relative_offset(start, trailer.len())?;
            trailer.extend_from_slice(value);
            trailer.resize(trailer.len() + (4 - value.len() % 4) % 4, 0);
            at - MAKER_BASE
        };
        directory.push([
            u32::from(tag.id),
            tag.effective_element_size,
            tag.bytes,
            value_or_offset,
        ]);
    }

    let maker_directory = relative_offset(start, trailer.len())? - MAKER_BASE;
    put_u32(&mut trailer, u32::try_from(directory.len())?);
    put_u32(&mut trailer, 0);
    for entry in directory.into_iter().flatten() {
        put_u32(&mut trailer, entry);
    }
    let maker_bytes = relative_offset(start, trailer.len())? - MAKER_BASE;
    let mut exif_entries = Vec::with_capacity(4);
    if let Ok(iso @ 1..=65535) = scalar(&by_id, 0x105) {
        exif_entries.push((0x8827, 3, 1, iso));
    }
    exif_entries.push((0x927c, 7, maker_bytes, MAKER_BASE));
    for (id, maker_id) in [(0xa002, 0x10c), (0xa003, 0x10d)] {
        let size = scalar(&by_id, maker_id)?;
        exif_entries.push((id, if size <= u32::from(u16::MAX) { 3 } else { 4 }, 1, size));
    }
    let exif = relative_offset(start, trailer.len())?;
    append_ifd(&mut trailer, &exif_entries);
    let ifd = relative_offset(start, trailer.len())?;
    append_ifd(&mut trailer, &[(0x8769, 4, 1, exif)]);
    relative_offset(start, trailer.len())?;

    let mut header = *b"II*\0\0\0\0\0IIIICwaR\0\0\0\0";
    header[4..8].copy_from_slice(&ifd.to_le_bytes());
    header[16..20].copy_from_slice(&maker_directory.to_le_bytes());
    Ok((header, trailer))
}

/// Write a complete wire payload, including the padding sent by the back.
pub(crate) fn write(tags: &[ImageInfoTag], source: &Path, destination: &Path) -> Result<()> {
    let input = File::open(source).context("open Enhanced raw frame")?;
    let raw_bytes =
        u32::try_from(input.metadata()?.len()).context("Enhanced raw frame is too large")?;
    ensure!(
        raw_bytes > 4 && raw_bytes % 2 == 0,
        "invalid Enhanced raw frame length"
    );
    let (header, trailer) = build_envelope(tags, raw_bytes)?;
    let output = File::options()
        .write(true)
        .create_new(true)
        .open(destination)
        .context("create Enhanced IIQ")?;
    let write_result = (|| -> Result<()> {
        let mut input = BufReader::new(input);
        let mut output = BufWriter::new(output);
        output.write_all(&header)?;
        let mut buffer = [0u8; 64 * 1024];
        let mut remaining = raw_bytes as usize;
        while remaining != 0 {
            let bytes = remaining.min(buffer.len());
            let chunk = &mut buffer[..bytes];
            input.read_exact(chunk).context("read Enhanced raw frame")?;
            // The native receiver performs the same U16 swap for compressed RAW.
            for pair in chunk.chunks_exact_mut(2) {
                pair.swap(0, 1);
            }
            output.write_all(chunk)?;
            remaining -= bytes;
        }
        ensure!(
            input.read(&mut buffer[..1])? == 0,
            "Enhanced raw frame grew while packaging"
        );
        output.write_all(&trailer)?;
        output.flush()?;
        output.get_ref().sync_all()?;
        Ok(())
    })();
    if write_result.is_err() {
        let _ = fs::remove_file(destination);
    }
    write_result.context("write Enhanced IIQ")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{path::PathBuf, time::SystemTime};

    struct Scratch(PathBuf);

    impl Scratch {
        fn new() -> Result<Self> {
            let now = SystemTime::now().duration_since(SystemTime::UNIX_EPOCH)?;
            let path = std::env::temp_dir().join(format!(
                "phaseone-enhanced-iiq-{}-{}",
                std::process::id(),
                now.as_nanos()
            ));
            fs::create_dir(&path)?;
            Ok(Self(path))
        }
    }

    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn tag(id: u16, element_bytes: u16, value: Vec<u8>) -> ImageInfoTag {
        ImageInfoTag {
            id,
            declared_element_size: element_bytes,
            effective_element_size: u32::from(element_bytes),
            bytes: value.len() as u32,
            inline: value.len() <= 4,
            big_endian_value: value,
        }
    }

    fn geometry(encoding: u32) -> Vec<ImageInfoTag> {
        [2, 2, 0, 0, 2, 2, encoding]
            .iter()
            .enumerate()
            .map(|(i, value)| tag(0x108 + i as u16, 4, value.to_be_bytes().to_vec()))
            .collect()
    }

    fn u32_at(bytes: &[u8], at: usize) -> u32 {
        u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap())
    }

    #[test]
    fn packages_all_wire_bytes_and_metadata_without_overwriting() -> Result<()> {
        let scratch = Scratch::new()?;
        let source = scratch.0.join("wire.raw");
        let destination = scratch.0.join("frame.iiq");
        let wire: Vec<u8> = (1..=14).collect();
        fs::write(&source, &wire)?;
        let mut tags = geometry(5);
        tags.push(tag(ROW_OFFSETS, 4, vec![0, 0, 0, 0, 0, 0, 0, 8]));
        tags.push(tag(0x102, 1, b"SERIAL\0".to_vec()));
        write(&tags, &source, &destination)?;
        let output = fs::read(&destination)?;

        assert_eq!(&output[..4], b"II*\0");
        assert_eq!(&output[8..16], b"IIIICwaR");
        assert_eq!(
            &output[20..34],
            &[2, 1, 4, 3, 6, 5, 8, 7, 10, 9, 12, 11, 14, 13]
        );
        let outer = u32_at(&output, 4) as usize;
        let exif = u32_at(&output, outer + 10) as usize;
        assert_eq!(&output[outer..outer + 6], &[1, 0, 0x69, 0x87, 4, 0]);
        assert_eq!(&output[exif..exif + 6], &[3, 0, 0x7c, 0x92, 7, 0]);
        assert_eq!(u32_at(&output, exif + 6), exif as u32 - 8);
        assert_eq!(u32_at(&output, exif + 10), 8);
        let maker = 8 + u32_at(&output, 16) as usize;
        assert_eq!(u32_at(&output, maker), 10);
        let entry =
            |index: usize, field: usize| u32_at(&output, maker + 8 + index * 16 + field * 4);
        assert_eq!(
            [entry(0, 0), entry(0, 1), entry(0, 2), entry(0, 3)],
            [0x10f, 2, 14, 12]
        );
        let row_offsets = 8 + entry(8, 3) as usize;
        assert_eq!(
            [
                u32_at(&output, row_offsets),
                u32_at(&output, row_offsets + 4)
            ],
            [0, 8]
        );
        let serial = 8 + entry(9, 3) as usize;
        assert_eq!(&output[serial..serial + 7], b"SERIAL\0");

        assert!(write(&tags, &source, &destination).is_err());
        assert_eq!(fs::read(&destination)?, output);
        Ok(())
    }

    #[test]
    fn validates_raw_geometry_format_and_required_rows() {
        assert!(build_envelope(&geometry(0), 8).is_ok());
        assert!(build_envelope(&geometry(0), 6).is_err());
        assert!(build_envelope(&geometry(4), 8).is_err());
        assert!(build_envelope(&geometry(5), 8).is_err());
        let mut tags = geometry(3);
        tags.push(tag(ROW_OFFSETS, 4, vec![0, 0, 0, 0, 0, 0, 0, 8]));
        assert!(build_envelope(&tags, 8).is_err());
        assert!(build_envelope(&tags, 12).is_ok());
        tags[4] = tag(0x10c, 4, 3u32.to_be_bytes().to_vec());
        assert!(build_envelope(&tags, 12).is_err());
    }

    #[test]
    fn format_six_validates_physical_offsets_without_reordering_maker_rows() -> Result<()> {
        let mut tags = geometry(6);
        tags.push(tag(ROW_OFFSETS, 4, vec![0, 0, 0, 4, 0, 0, 0, 0]));
        let (header, trailer) = build_envelope(&tags, 8)?;
        let raw_end = 28;
        let maker = (8 + u32_at(&header, 16) - raw_end) as usize;
        let rows = (8 + u32_at(&trailer, maker + 8 + 8 * 16 + 12) - raw_end) as usize;
        assert_eq!([u32_at(&trailer, rows), u32_at(&trailer, rows + 4)], [4, 0]);
        assert!(build_envelope(&tags, 6).is_err());
        tags[7] = tag(ROW_OFFSETS, 4, vec![0; 8]);
        assert!(build_envelope(&tags, 8).is_err());
        Ok(())
    }
}
