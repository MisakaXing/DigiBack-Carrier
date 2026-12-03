#!/usr/bin/env python3
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest
import restart_render_bridge as bridge


class BridgeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.capture = self.root / 'capture'
        self.capture.mkdir()
        self.cal = self.capture / 'connection-calibration'
        self.cal.mkdir()
        self.profiles = self.root / 'profiles'
        self.profiles.mkdir()
        self.output = self.root / 'derived'
        self.raw = struct.pack('>16H', 0, 1, 255, 256, 4095, 65535, *range(10))
        (self.capture / 'sensor.u16be.raw').write_bytes(self.raw)
        blob = bytearray(64)
        blob[:4] = b'IIII'
        struct.pack_into('<I', blob, 8, 12)
        struct.pack_into('<II', blob, 12, 2, 0)
        struct.pack_into('<III', blob, 20, 0x407, 9, 44)
        struct.pack_into('<III', blob, 32, 0x400, 8, 56)
        blob[44:53] = b'CC001454\0'
        struct.pack_into('<4H', blob, 56, 1, 2, 129, 0)
        (self.cal / 'calibration.bin').write_bytes(blob)
        self.camera = dict(guid='00e05800008405ae', model_code=80, width=4, height=4,
                           base_iso=50, generation=3, bytes_per_sample=2)
        self.report = dict(mode='capture', camera=self.camera, acquisition_error=None,
                           pixel_processing_applied=False, iso=50, software_gain=1,
                           frame=dict(transport_complete=True, sensor_byte_order='big-endian-wire',
                                      sensor_bytes=32, expected_sensor_bytes=32,
                                      sensor_sha256=hashlib.sha256(self.raw).hexdigest()))
        self.cr = dict(calibration_download_complete=True, download_error=None, camera=self.camera,
                       requested_bytes=64, completed_bytes=64,
                       payload_sha256=hashlib.sha256(blob).hexdigest(), reported_checksum16=123)
        self.save()
        (self.profiles / 'H25.json').write_text(json.dumps(dict(raw_width=4, raw_height=4,
            crop=[1, 1, 2, 2], cfa='GBRG', white_level=65535, black_correction=False,
            color_matrix=[1, 0, 0, 0, 1, 0, 0, 0, 1])))

    def save(self):
        (self.capture / 'result.json').write_text(json.dumps(self.report))
        (self.cal / 'result.json').write_text(json.dumps(self.cr))

    def run_bridge(self):
        return bridge.prepare(self.capture, self.output, self.profiles)

    def test_numeric_samples_and_calibration_identity_preserved(self):
        meta = self.run_bridge()
        derived = (self.output / 'sensor-u16le.bin').read_bytes()
        self.assertEqual(struct.unpack('<16H', derived), struct.unpack('>16H', self.raw))
        self.assertEqual((self.capture / 'sensor.u16be.raw').read_bytes(), self.raw)
        self.assertEqual(meta['serial'], 'CC001454')
        self.assertNotIn('camera_status', meta)
        self.assertNotIn('captured_at_unix_ms', meta)
        defects = bridge.read_json(self.output / 'calibration.json')
        self.assertEqual(defects['defects'], [[1, 2, 129, 0]])

    def test_different_camera_cannot_supply_calibration(self):
        self.cr['camera'] = dict(self.camera, guid='00e05800008404a9')
        self.save()
        with self.assertRaisesRegex(ValueError, 'different GUID'): self.run_bridge()
        self.assertFalse(self.output.exists())

    def test_incomplete_capture_not_published(self):
        self.report['frame']['transport_complete'] = False
        self.save()
        with self.assertRaisesRegex(ValueError, 'complete native'): self.run_bridge()
        self.assertFalse(self.output.exists())

    def test_source_corruption_rejected(self):
        (self.capture / 'sensor.u16be.raw').write_bytes(bytes(32))
        with self.assertRaisesRegex(ValueError, 'sensor SHA'): self.run_bridge()

    def test_calibration_corruption_rejected(self):
        (self.cal / 'calibration.bin').write_bytes(bytes(64))
        with self.assertRaisesRegex(ValueError, 'calibration SHA'): self.run_bridge()

    def test_missing_gain_not_silently_defaulted(self):
        self.report['software_gain'] = None
        self.camera['primary_capabilities'] = 1 << 14
        self.save()
        with self.assertRaisesRegex(ValueError, 'missing direct'): self.run_bridge()

    def test_output_is_not_overwritten(self):
        self.output.mkdir()
        (self.output / 'sentinel').write_text('keep')
        with self.assertRaises(FileExistsError): self.run_bridge()
        self.assertEqual((self.output / 'sentinel').read_text(), 'keep')

    def test_bad_calibration_directory_is_rejected(self):
        blob = bytearray((self.cal / 'calibration.bin').read_bytes())
        struct.pack_into('<I', blob, 8, 0xfffffff0)
        with self.assertRaisesRegex(ValueError, 'truncated'): bridge.calibration_entries(blob)


if __name__ == '__main__':
    unittest.main()
