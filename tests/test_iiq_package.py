"""Real native fixture round-trip and per-body / double-correction checks."""
import copy
import hashlib
from datetime import datetime
from zoneinfo import ZoneInfo
import subprocess
import importlib.util
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import package_h25_iiq as package
sys.path.insert(0, str(ROOT / "modules/storage"))
import mirror_capture
from unittest.mock import patch


class NativeIiqPackage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.native = (ROOT / "evidence/h25-native-20261104/14793/original.IIQ").read_bytes()
        cls.tags = package.private_tags(cls.native)
        cls.raw = (ROOT / "evidence/h25-native-20261104/14793/sensor-u16le.bin").read_bytes()
        cls.blob = (ROOT / "profiles/calibration/CC001454.bin").read_bytes()
        cls.profile = json.loads((ROOT / "profiles/calibration/CC001454.json").read_text())
        cls.meta = {"serial": "CC001454", "model_id": 80, "iso": 50,
                    "raw_width": 4134, "raw_height": 5488, "cfa": "GBRG",
                    "crop": [26, 22, 4096, 5455], "factory_active_area": [26, 21, 4096, 5456],
                    "as_shot_wb": list(struct.unpack("<3f", cls.tags[0x107][2])),
                    "camera_status": {"exposure_seconds": 1.399, "exposure_microseconds": 1399000},
                    "calibration_sha256": cls.profile["calibration_sha256"]}
        cls.tmp = tempfile.TemporaryDirectory()
        cls.preview = Path(cls.tmp.name) / "preview.jpg"
        Image.new("RGB", (32, 24), "gray").save(cls.preview)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_native_sensor_and_whole_factory_blob_survive(self):
        data = package.make_file(self.raw, self.meta, self.native, self.preview, self.blob, self.profile,
                                 self.tags[0x10f][2][len(self.raw):])
        tags = package.private_tags(data)
        self.assertEqual(tags[0x10f][2][:len(self.raw)], self.tags[0x10f][2][:len(self.raw)])
        self.assertEqual(tags[0x10f], self.tags[0x10f])
        self.assertEqual(tags[0x110], self.tags[0x110])
        self.assertEqual(tags[0x107], self.tags[0x107])
        self.assertEqual([tags[t][2] for t in (0x10a, 0x10b, 0x10c, 0x10d)], [26, 21, 4096, 5456])
        # Per-shot reference fields must not leak into a new camera exposure.
        self.assertNotIn(0x112, tags)
        self.assertNotIn(0x212, tags)
        spec = importlib.util.spec_from_file_location("compare_iiq", ROOT / "tools/compare-iiq.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        result = module.compare(self.native, data)
        self.assertFalse(result["byte_identical"])
        self.assertTrue(result["uncompressed_sensor_equal"])
        self.assertTrue(result["factory_calibration_equal"])
        self.assertEqual(result["capture_one_render_equivalence"], "not-established")

    def test_lightphase_native_raw_layout_and_preview(self):
        source_path = next(ROOT.glob("*15739.IIQ"))
        source = source_path.read_bytes()
        tags = package.private_tags(source)
        meta = json.loads((ROOT/"artifacts/reference-15739/meta.json").read_text())
        meta["camera_status"] = {"exposure_seconds": tags[0x101][2] / 1000}
        raw = (ROOT/"artifacts/reference-15739/sensor-u16le.bin").read_bytes()
        tail = tags[0x10f][2][len(raw):]
        spec=importlib.util.spec_from_file_location("import_cal", ROOT/"tools/import-iiq-calibration.py")
        calibration=importlib.util.module_from_spec(spec)
        spec.loader.exec_module(calibration)
        profile, blob=calibration.extract(source_path,"GBRG",66)
        meta["calibration_sha256"]=profile["calibration_sha256"]
        data = package.make_file(raw, meta, source, self.preview, blob, profile, tail)
        actual = package.private_tags(data)
        for tag in (0x100,0x103,0x106,0x108,0x109,0x10a,0x10b,0x10c,0x10d,0x10f,0x110,0x300):
            self.assertEqual(actual[tag], tags[tag], hex(tag))
        image = Path(self.tmp.name)/"lightphase.IIQ"
        image.write_bytes(data)
        with Image.open(image) as preview:
            self.assertEqual(preview.size, (545,409))

    def test_publication_keeps_only_selected_outputs_and_retries(self):
        with tempfile.TemporaryDirectory() as directory:
            source, internal, sd = [Path(directory)/name for name in ("stage","internal","sd")]
            for root in (source, internal, sd):
                root.mkdir()
            (source/"frame.IIQ").write_bytes(b"raw container")
            (source/"developed.jpg").write_bytes(b"jpeg bytes")
            (source/"meta.json").write_bytes(b"diagnostic")
            stem="H25-CC001454-14888"
            with patch.object(mirror_capture,"photo_root"):
                for _ in range(2):
                    mirror_capture.publish(source,"frame.IIQ","developed.jpg",
                                           [internal,sd],"202611",stem)
                for root in (internal,sd):
                    self.assertEqual(sorted(p.name for p in (root/"202611").iterdir()),
                                     [stem+".IIQ",stem+".jpg"])
                mirror_capture.publish(source,"frame.IIQ","",[internal],"2026/11/20",stem)
                self.assertEqual([p.name for p in (internal/"2026/11/20").iterdir()],[stem+".IIQ"])
                (source/"frame.IIQ").write_bytes(b"another capture")
                with self.assertRaisesRegex(RuntimeError,"已存在"):
                    mirror_capture.publish(source,"frame.IIQ","",[internal],"202611",stem)
                self.assertEqual((internal/"202611"/(stem+".IIQ")).read_bytes(),b"raw container")

    def test_cross_serial_version_and_defect_profile_rejected(self):
        for key, value in (("serial", "CC001193"), ("cfa", "RGGB"), ("model_id", 66), ("raw_width", 3120), ("calibration_sha256", "0" * 64)):
            p = copy.deepcopy(self.profile)
            p[key] = value
            with self.assertRaises(ValueError):
                package.validate_calibration(self.blob, self.meta, p)
        p = copy.deepcopy(self.profile)
        p["serial"] = "CC001193"
        m = dict(self.meta, serial="CC001193")
        with self.assertRaisesRegex(ValueError, "serial differs"):
            package.validate_calibration(self.blob, m, p)
        p = copy.deepcopy(self.profile)
        p["defects"] = p["defects"][:-1]
        with self.assertRaisesRegex(ValueError, "defect profile differs"):
            package.validate_calibration(self.blob, self.meta, p)

    def test_baked_static_repair_and_wrong_model_rejected(self):
        for change in ({"factory_defects": {"applied": True}}, {"spatial_calibration": {"applied": True}},
                       {"factory_static_corrected": True}, {"factory_active_area": [26, 22, 4096, 5455]},
                       {"model_id": 66}):
            with self.assertRaises(ValueError):
                package.make_file(self.raw, dict(self.meta, **change), self.native, self.preview, self.blob, self.profile)

    def test_reference_calibration_is_never_borrowed(self):
        meta = dict(self.meta, serial="CC001193")
        data = package.make_file(self.raw, meta, self.native, self.preview)
        self.assertNotIn(0x110, package.private_tags(data))

    def test_malformed_outer_directory_and_payload_rejected(self):
        bad = bytearray(self.native)
        struct.pack_into("<I", bad, 16, len(bad) + 1)
        with self.assertRaises(ValueError):
            package.private_tags(bad)
        with self.assertRaises(ValueError):
            package.private_tags(self.native[:20])

    def test_sensor_checksum_and_captured_tail_are_checked(self):
        with self.assertRaisesRegex(ValueError, "capture checksum"):
            package.make_file(self.raw, dict(self.meta, sensor_sha256="0" * 64), self.native, self.preview)
        for tail in (bytes(4094), b"x"):
            with self.assertRaisesRegex(ValueError, "transport tail"):
                package.make_file(self.raw, self.meta, self.native, self.preview, transport_trailing=tail)

    @staticmethod
    def comparator():
        spec=importlib.util.spec_from_file_location("compare_iiq", ROOT/"tools/compare-iiq.py")
        module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);return module

    def native_capture_meta(self):
        meta=copy.deepcopy(self.meta)
        meta.update(captured_at_unix_ms=int(datetime(2026,11,4,14,4,30,tzinfo=ZoneInfo("Asia/Shanghai")).timestamp()*1000),
                    captured_at_timezone="Asia/Shanghai",captured_at_source="native-fixture-current-shot-metadata",
                    image_counter=14793,base_iso=50,software_gain=1)
        meta["camera_status"]["registers"]={"image_counter":14793,"gain_word":0}
        return meta

    def test_no_reference_native_tiff_exif_schema_and_values(self):
        meta=self.native_capture_meta()
        data=package.make_file(self.raw,meta,preview_jpeg=self.preview,calibration=self.blob,calibration_profile=self.profile)
        native=self.comparator().tiff_directories(self.native);actual=self.comparator().tiff_directories(data)
        self.assertEqual(actual["root_ifd"],native["root_ifd"])
        self.assertEqual(set(actual["exif_ifd"]),set(native["exif_ifd"]))
        for tag,field in native["exif_ifd"].items():
            self.assertEqual(actual["exif_ifd"][tag]["kind"],field["kind"],tag)
            if tag!="0x927c":self.assertEqual(actual["exif_ifd"][tag],field,tag)
        self.assertNotIn("0x0112",actual["root_ifd"])
        self.assertNotIn("0x829a",actual["exif_ifd"])
        self.assertNotIn("0xa001",actual["exif_ifd"])
        self.assertEqual(package.private_tags(data)[0x112],self.tags[0x112])
        self.assertEqual(package.private_tags(data)[0x113],self.tags[0x113])

    def test_tiff_ifds_and_external_values_are_word_aligned(self):
        data=package.make_file(self.raw,self.native_capture_meta(),preview_jpeg=self.preview,
                               calibration=self.blob,calibration_profile=self.profile)
        widths={1:1,2:1,3:2,4:4,5:8,7:1,9:4,10:8}
        first=struct.unpack_from("<I",data,4)[0]
        self.assertEqual(first%2,0)
        def check(offset):
            self.assertEqual(offset%2,0)
            count=struct.unpack_from("<H",data,offset)[0];rows={}
            for i in range(count):
                tag,kind,n,value=struct.unpack_from("<HHII",data,offset+2+12*i)
                if n*widths[kind]>4:self.assertEqual(value%2,0,f"tag {tag:#x} external offset {value}")
                rows[tag]=value
            return rows
        root=check(first);check(root[34665])
        self.assertEqual(root[273]%2,0)

    def test_native_unique_id_matches_both_original_samples(self):
        self.assertEqual(package.native_unique_id("CC001454",80,0,14793),"00E058000050000000008405AE0039C9")
        self.assertEqual(package.native_unique_id("CC001454",80,0,14794),"00E058000050000000008405AE0039CA")
        self.assertIsNone(package.native_unique_id("unknown",80,0,14793))
        self.assertIsNone(package.native_unique_id("CC001454",80,0,None))

    def test_render_report_is_checksum_bound_and_actual_wb_wins(self):
        meta=dict(self.meta,as_shot_wb=[4,1,.5])
        report={"raw_sha256":hashlib.sha256(self.raw).hexdigest(),"wb":[2,1,1.5]}
        data=package.make_file(self.raw,meta,preview_jpeg=self.preview,render_report=report)
        self.assertEqual(struct.unpack("<3f",package.private_tags(data)[0x107][2]),(2,1,1.5))
        with self.assertRaisesRegex(ValueError,"render report"):
            package.make_file(self.raw,meta,preview_jpeg=self.preview,render_report=dict(report,raw_sha256="0"*64))

    def test_missing_time_and_counter_are_not_export_time_or_md5(self):
        data=package.make_file(self.raw,self.meta,preview_jpeg=self.preview)
        exif=self.comparator().tiff_directories(data)["exif_ifd"]
        self.assertNotIn("0x9003",exif);self.assertNotIn("0x9004",exif);self.assertNotIn("0xa420",exif)
        self.assertEqual(package.capture_time(self.meta)[2]["source"],"missing")
        timed=self.native_capture_meta()
        a=package.capture_time(timed)
        b=package.capture_time(timed,offset_minutes=0)
        self.assertEqual(a[0],b"2026:11:04 14:04:30\0")
        self.assertEqual(b[0],b"2026:11:04 06:04:30\0")

    def test_recorded_post_frame_status_time_is_counter_bound(self):
        with tempfile.TemporaryDirectory() as temp:
            path=Path(temp)/"meta.json";meta=copy.deepcopy(self.meta)
            meta["camera_status"]["registers"]={"image_counter":14798};path.write_text(json.dumps(meta))
            event={"event":"post_frame_status","event_unix_ms":1793785900651,"status":{"registers":{"image_counter":14798}}}
            (path.parent/"restore.jsonl").write_text(json.dumps(event)+"\n")
            loaded=package.load_capture_metadata(path)
            self.assertEqual(loaded["captured_at_source"],"recorded-post-frame-status")
            self.assertEqual(loaded["captured_at_unix_ms"],event["event_unix_ms"])
            event["status"]["registers"]["image_counter"]=14799
            (path.parent/"restore.jsonl").write_text(json.dumps(event)+"\n")
            self.assertNotIn("captured_at_unix_ms",package.load_capture_metadata(path))

    def test_existing_sensor_is_verified_and_file_never_rewritten(self):
        meta=self.native_capture_meta();a=package.make_file(self.raw,meta,preview_jpeg=self.preview)
        self.assertTrue(package.validate_existing(a,a)["idempotent_existing"])
        other=package.make_file(self.raw,dict(meta,as_shot_wb=[4,1,2]),preview_jpeg=self.preview)
        self.assertFalse(package.validate_existing(a,other)["stored_wb_matches_requested"])
        wrong=bytearray(a);wrong[20]^=1
        with self.assertRaisesRegex(ValueError,"sensor differs"):package.validate_existing(bytes(wrong),a)

    def test_cli_without_reference_is_idempotent_and_reports_missing_calibration(self):
        with tempfile.TemporaryDirectory() as temp:
            root=Path(temp);meta=self.native_capture_meta();meta.update(raw_file="sensor-u16le.bin",calibration_available=False)
            (root/"sensor-u16le.bin").write_bytes(self.raw);(root/"meta.json").write_text(json.dumps(meta))
            output=root/"capture.IIQ"
            command=[sys.executable,str(ROOT/"tools/package_h25_iiq.py"),"--meta",str(root/"meta.json"),"--preview",str(self.preview),"--output",str(output)]
            first=json.loads(subprocess.check_output(command,text=True));mtime=output.stat().st_mtime_ns
            second=json.loads(subprocess.check_output(command,text=True))
            self.assertEqual(output.stat().st_mtime_ns,mtime)
            self.assertEqual(first["calibration_status"],"missing")
            self.assertIn("factory_calibration",first["missing_fields"])
            self.assertTrue(second["idempotent_existing"])
            self.assertFalse(second["capture_one_byte_equivalence"])


if __name__ == "__main__":
    unittest.main()
