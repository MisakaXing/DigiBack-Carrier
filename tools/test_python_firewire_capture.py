#!/usr/bin/env python3
"""Offline safety/decoder tests for the independent Linux Python capture."""
import importlib.util
import json
from pathlib import Path
import struct
import unittest

spec = importlib.util.spec_from_file_location('python_capture', Path(__file__).with_name('python-firewire-capture.py'))
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


class CaptureTests(unittest.TestCase):
    def setUp(self):
        self.fixture = json.loads((Path(__file__).resolve().parents[1]/'evidence/c1-sensor-activation-20261115/ppb-camera1/probe-connected.json').read_text())
        self.camera = next(d for d in self.fixture['devices'] if d['model_id'] == 0x50)

    def test_h25_identity_uses_rom_and_crc(self):
        identity = m.parse_rom(self.camera['rom']['words'])
        self.assertEqual(identity['guid'], '00e05800008405ae')
        self.assertEqual(identity['serial'], 'CC001454')
        self.assertEqual(identity['model_id'], 0x50)
        self.assertEqual(identity['bases']['ISCSR'], self.camera['csr_bases']['ISCSR'])

    def test_bus_crc_corruption_rejected(self):
        words = self.camera['rom']['words'][:]
        words[3] ^= 1
        with self.assertRaisesRegex(RuntimeError, 'CRC'):
            m.parse_rom(words)

    def test_directory_crc_corruption_rejected(self):
        words = self.camera['rom']['words'][:]
        words[19] ^= 1
        with self.assertRaisesRegex(RuntimeError, 'CRC'):
            m.parse_rom(words)

    @staticmethod
    def event(channel=3, size=4096):
        header = (size << 16) | (channel << 8) | (10 << 4)
        return struct.pack('<QIII', m.RX_COOKIE, 3, 99, 8)+struct.pack('>II', header, 0x12345678)

    def test_receive_header_big_endian_and_slot(self):
        rows = m.iso_headers(self.event(), 3, 128, 11345)
        self.assertEqual(rows, [(128, 4096, 0x100003a0, 0x12345678)])

    def test_wrong_channel_rejected(self):
        with self.assertRaisesRegex(RuntimeError, 'channel'):
            m.iso_headers(self.event(), 4, 0, 11345)

    def test_truncated_header_rejected(self):
        with self.assertRaisesRegex(RuntimeError, 'truncated'):
            m.iso_headers(self.event()[:-1], 3, 0, 11345)

    def test_completion_past_queue_rejected(self):
        with self.assertRaisesRegex(RuntimeError, 'exceeds'):
            m.iso_headers(self.event(), 3, 11345, 11345)

    def test_abi_offset_drift_rejected(self):
        fake = {'pointer_bytes': 8, 'structs': {'get_info': {'size': 40}},
                'offsets': {'get_info.rom': 4}}
        with self.assertRaisesRegex(RuntimeError, 'offset'):
            m.validate_abi(fake)

    def test_generation_mismatch_disables_further_writes(self):
        cap = object.__new__(m.Capture)
        cap.valid, cap.generation, cap.fd = True, 7, 5
        def info(_):
            raise RuntimeError('generation 7 -> 8')
        cap.info = info
        with self.assertRaises(RuntimeError):
            cap.check()
        self.assertFalse(cap.valid)
        with self.assertRaisesRegex(RuntimeError, 'stale'):
            cap.check()

    def test_iso50_preparation_mode_then_same_gain(self):
        cap = object.__new__(m.Capture)
        cap.isc, cap.saved = 0x10000, []
        cap.transact = lambda a: 0 if a == cap.isc+0x208 else 0x12340000
        writes = []
        cap.write_verified = lambda a, v: writes.append((a, v))
        cap.refresh()
        self.assertEqual(writes, [(cap.isc+0x208, 0), (cap.isc+0x12c, 0x12340000)])
        self.assertEqual(cap.saved, [(cap.isc+0x12c, 0x12340000)])


if __name__ == '__main__':
    unittest.main()
