#!/usr/bin/env python3
"""Offline v2 RAW -> existing Qt renderer inputs. Never opens hardware or alters RAW.

Only verified LightPhase BB010542 and H25 layouts are supported. Serial identity
comes from tag 0x407 in a complete calibration transfer bound to the same GUID.
This is an endian/layout adapter, not a Capture One color/IIQ reproduction.
"""
import argparse
import array
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import struct
import sys


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_json(path):
    return json.loads(Path(path).read_text())


def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for part in iter(lambda: f.read(1024 * 1024), b''):
            h.update(part)
    return h.hexdigest()


def calibration_entries(blob):
    require(12 <= len(blob) <= 32 * 1024 * 1024 and blob[:4] == b'IIII',
            'unsupported calibration structure/byte order')
    def u32(at):
        require(0 <= at <= len(blob) - 4, 'truncated calibration integer')
        return struct.unpack_from('<I', blob, at)[0]
    directory = u32(8)
    count = u32(directory)
    require(directory + 8 + count * 12 <= len(blob), 'truncated calibration directory')
    entries = []
    for n in range(count):
        at = directory + 8 + 12 * n
        tag, size, offset = struct.unpack_from('<III', blob, at)
        require(size == 0 or offset + size <= len(blob), 'calibration payload outside blob')
        entries.append((tag, blob[offset:offset + size] if size else b''))
    serials = [data.split(b'\0', 1)[0].decode('ascii') for tag, data in entries if tag == 0x407]
    require(len(serials) > 0 and len(set(serials)) == 1, 'missing/conflicting factory serial')
    require(re.fullmatch(r'[A-Za-z0-9_-]{1,64}', serials[0]), 'invalid factory serial')
    return serials[0], entries


def swap_copy(source, target):
    """Bounded memory, preserve numerical samples exactly; source stays untouched."""
    with Path(source).open('rb') as inp, Path(target).open('xb') as out:
        for block in iter(lambda: inp.read(1024 * 1024), b''):
            require(len(block) % 2 == 0, 'odd sensor byte count')
            words = array.array('H')
            words.frombytes(block)
            words.byteswap()  # Always swap raw pairs, independent of host byte order.
            out.write(words.tobytes())


def exposure_metadata(report, capture):
    if 'iso' in report and report.get('software_gain') is not None:
        return report['iso'], report['software_gain'], 'capture result', None
    # The pre-catalog restart was fixed ISO50. Recover only a fully evidenced
    # ISO50/gain0 preparation, never infer an arbitrary ISO from image brightness.
    camera = report['camera']
    require(camera['base_iso'] == 50 and camera['primary_capabilities'] & (1 << 14) == 0,
            'missing direct/post-capture ISO metadata')
    journal = capture / 'control.jsonl'
    rows = [json.loads(line) for line in journal.read_text().splitlines() if line.strip()]
    prepared = [r['data'].get('iso') for r in rows if r.get('event') == 'image_prepared']
    armed = [r['data'].get('iso') for r in rows if r.get('event') == 'armed']
    require(prepared == [50] and armed == [50], 'legacy ISO50 preparation not unambiguously recorded')
    if camera['primary_capabilities'] & (1 << 17):
        writes = [(i, r['data']) for i, r in enumerate(rows) if r.get('event') == 'csr_write_attempt'
                  and r['data'].get('descriptor', '').lower() == '0x7839012c']
        require(len(writes) == 1 and writes[0][1].get('value') == 0, 'legacy gain0 write not established')
        i, attempt = writes[0]
        require(i + 1 < len(rows) and rows[i + 1]['event'] == 'csr_write_result'
                and rows[i + 1]['data'].get('address') == attempt['address']
                and rows[i + 1]['data'].get('acknowledged') is True, 'legacy gain0 not acknowledged')
    return 50, 1, 'fixed ISO50/gain0, explicit preparation and ACK in control.jsonl', digest(journal)


def prepare(capture, output, profiles, calibration=None):
    capture, output, profiles = map(lambda p: Path(p).resolve(), (capture, output, profiles))
    calibration = Path(calibration).resolve() if calibration else capture / 'connection-calibration'
    report = read_json(capture / 'result.json')
    camera, frame = report['camera'], report['frame']
    require(report.get('mode') == 'capture' and report.get('acquisition_error') is None,
            'capture did not complete successfully')
    require(frame.get('transport_complete') is True and frame.get('sensor_byte_order') == 'big-endian-wire',
            'requires complete native u16 big-endian sensor stream')
    require(report.get('pixel_processing_applied') is False, 'sensor processing state unknown')
    model = camera['model_code']
    require(model in (0x42, 0x50), 'no verified render layout for this model')
    width, height = camera['width'], camera['height']
    require(camera['bytes_per_sample'] == 2, 'only native two-byte samples supported')
    expected = width * height * 2
    raw = capture / 'sensor.u16be.raw'
    require(frame['sensor_bytes'] == frame['expected_sensor_bytes'] == expected == raw.stat().st_size,
            'sensor length does not match live geometry')
    require(digest(raw) == frame['sensor_sha256'], 'sensor SHA mismatch')
    cr = read_json(calibration / 'result.json')
    require(cr.get('calibration_download_complete') is True and cr.get('download_error') is None,
            'complete calibration download required; no stale-cache fallback')
    require(cr['camera']['guid'] == camera['guid'] and cr['camera']['model_code'] == model,
            'calibration belongs to a different GUID/model')
    blob_path = calibration / 'calibration.bin'
    blob = blob_path.read_bytes()
    blob_sha = hashlib.sha256(blob).hexdigest()
    require(cr['requested_bytes'] == cr['completed_bytes'] == len(blob), 'incomplete calibration length')
    require(blob_sha == cr['payload_sha256'], 'calibration SHA mismatch')
    serial, entries = calibration_entries(blob)
    require(model != 0x42 or serial == 'BB010542', 'LightPhase matrix only verified for BB010542')
    profile_path = profiles / ('H25.json' if model == 0x50 else 'BB010542.json')
    profile = read_json(profile_path)
    require((profile['raw_width'], profile['raw_height']) == (width, height), 'profile/live geometry mismatch')
    require(len(profile['color_matrix']) == 9 and all(math.isfinite(v) for v in profile['color_matrix']),
            'invalid reference color matrix')
    iso, gain, iso_source, journal_sha = exposure_metadata(report, capture)
    require(isinstance(gain, (int, float)) and math.isfinite(gain) and gain >= 1,
            'explicit post-capture software gain required')
    defects = []
    for tag, data in entries:
        if tag != 0x400:
            continue
        require(len(data) % 8 == 0, 'invalid defect record length')
        for record in struct.iter_unpack('<4H', data):
            require(record[0] < width and record[1] < height, 'defect outside sensor geometry')
            defects.append(list(record))
    keys = ('raw_width', 'raw_height', 'crop', 'cfa', 'white_level', 'black_correction',
            'color_matrix', 'color_matrix_scope', 'factory_daylight_wb', 'factory_daylight_wb_source',
            'display_flip', 'display_rotation_clockwise_degrees')
    meta = {key: profile[key] for key in keys if key in profile}
    identity = dict(guid=int(camera['guid'], 16), serial=serial, model_id=model,
                    length=len(blob), calibration_id=cr['reported_checksum16'],
                    extra_id=cr.get('calibration_identity_field'))
    meta.update(model_id=model, model='H 25' if model == 0x50 else 'LightPhase', provider='phase-one-csr',
                guid=camera['guid'], generation=camera['generation'], serial=serial,
                iso=iso, base_iso=camera['base_iso'], software_gain=gain, iso_source=iso_source,
                raw_file='sensor-u16le.bin', source_sensor_sha256=frame['sensor_sha256'],
                live_bb01=model == 0x42, calibration_available=True,
                calibration_profile='calibration.json', calibration_fullblob='calibration.bin',
                calibration_sha256=blob_sha, calibration_identity=identity,
                calibration_source='explicit complete restart download, GUID/model and blob serial bound',
                calibration_status='available; device checksum algorithm not verified',
                factory_defects_corrected=False, factory_source_calibrated=False,
                calibration_corrections_applied_to_raw=False,
                capture_source=str(capture), counter_before=report.get('counter_before'),
                counter_after=report.get('counter_after'), new_exposure=report.get('new_exposure'))
    if model == 0x42:
        meta['color_matrix_scope'] = 'BB010542 reference matrix; not a newly measured illuminant or scene WB'
    defect_profile = dict(serial=serial, model_id=model, raw_width=width, raw_height=height,
                          cfa=meta['cfa'], calibration_sha256=blob_sha, calibration_identity=identity,
                          calibration_fullblob='calibration.bin', defects=defects,
                          unhandled_defect_types=sorted({r[2] for r in defects} - {129, 131, 137}),
                          raw_black_domain='sensor-native-unsubtracted',
                          all_native_corrections_implemented=False,
                          source='raw calibration tag 0x400; existing independent renderer repair')
    # No fabricated exposure, as-shot WB, timestamp, orientation measurement or IIQ EXIF.
    provenance = dict(version=1, capture_result_sha256=digest(capture / 'result.json'),
                      calibration_result_sha256=digest(calibration / 'result.json'),
                      iso_source=iso_source, iso_journal_sha256=journal_sha,
                      render_profile_sha256=digest(profile_path), source_raw_sha256=frame['sensor_sha256'],
                      calibration_sha256=blob_sha, calibration_checksum_verified=False,
                      source_raw_modified=False, unknown_metadata=['physical exposure time', 'as-shot white balance',
                      'physical shutter timestamp', 'measured camera orientation'],
                      limitations=['Reference color matrix and existing renderer are not proven C1-identical.',
                                   'RAW brightness is not inferred from power, exposure counter or transfer success.'])
    output.mkdir(parents=True, exist_ok=False)
    swap_copy(raw, output / 'sensor-u16le.bin')
    meta['sensor_sha256'] = digest(output / 'sensor-u16le.bin')
    shutil.copyfile(blob_path, output / 'calibration.bin')
    for name, content in [('meta.json', meta), ('calibration.json', defect_profile), ('bridge-provenance.json', provenance)]:
        (output / name).write_text(json.dumps(content, indent=2) + '\n')
    return meta


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--capture', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--profiles', type=Path, default=Path(__file__).resolve().parents[1] / 'profiles')
    parser.add_argument('--calibration', type=Path)
    args = parser.parse_args()
    meta = prepare(args.capture, args.out, args.profiles, args.calibration)
    print(json.dumps({'meta': str(args.out.resolve() / 'meta.json'), 'serial': meta['serial'],
                      'sensor_sha256': meta['sensor_sha256'], 'calibration_sha256': meta['calibration_sha256']}))


if __name__ == '__main__':
    try:
        main()
    except (ValueError, KeyError, OSError) as error:
        print(f'render bridge: {error}', file=sys.stderr)
        sys.exit(1)
