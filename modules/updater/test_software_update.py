import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import software_update as update
import phaseone_update as engine


class BinaryUpdateTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.stage = self.root/"payload"
        for name in update.REQUIRED | {"share/calibration/model/manifest.json","share/calibration/model/gain.zlib"}:
            path = self.stage/name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode())
        self.package = self.root/"update.bin"
        update.pack(self.stage, self.package, "new")

    def verify(self):
        with self.package.open("rb") as f, update.verified_snapshot(f,self.root,lambda *_: None) as result:
            return result[1]

    def test_tampering_truncation_and_trailer_are_rejected(self):
        original = self.package.read_bytes()
        self.assertEqual(self.verify()["release"], "new")
        with self.package.open("rb") as source:
            tag = update.package_metadata(source)
        altered = original.replace(tag["built_at"].encode()[:4], b"2045", 1)
        self.assertNotEqual(altered, original)
        self.package.write_bytes(altered)
        with self.assertRaisesRegex(engine.UpdateError, "SHA-256"):
            self.verify()
        for offset in (0, update.HEADER.size, len(original)-5):
            changed = bytearray(original)
            changed[offset] ^= 1
            self.package.write_bytes(changed)
            with self.assertRaises(engine.UpdateError):
                self.verify()
        for data in (original[:-1], original+b'x'):
            self.package.write_bytes(data)
            with self.assertRaises(engine.UpdateError):
                self.verify()

    def test_snapshot_is_independent_of_removable_source(self):
        with self.package.open("rb") as f, update.verified_snapshot(f,self.root,lambda *_: None) as result:
            self.package.write_bytes(b'replaced')
            store = engine.Store(self.root/'app', update.BOARD, update.ARCH)
            store.install(result[0])
            self.assertEqual(store.verify_release('new'), result[1])

    def test_previous_format_checks_payload_without_signature(self):
        archive = self.root/"old-payload"
        engine.pack(self.stage, archive, "legacy", update.BOARD, update.ARCH)
        data = archive.read_bytes()
        self.package.write_bytes(update.LEGACY.pack(update.LEGACY_MAGIC, len(data), hashlib.sha256(data).digest())+
                                 bytes(update.LEGACY_EXTRA)+data)
        with self.package.open("rb") as source:
            self.assertEqual(update.package_metadata(source), {})
        self.assertEqual(self.verify()["release"], "legacy")

    def test_missing_frontend_refused(self):
        (self.stage/"share/tools/web/portal.js").unlink()
        with self.assertRaisesRegex(engine.UpdateError,"portal.js"):
            update.pack(self.stage, self.root/"missing.bin", "missing")

    def test_process_loss_during_write_and_after_link_switch(self):
        store = engine.Store(self.root/'app', update.BOARD, update.ARCH)
        temporary = self.root/'release.tar.gz'
        check = [sys.executable,'-c','pass']
        for version in ('old','new'):
            engine.pack(self.stage, temporary, version, update.BOARD, update.ARCH)
            if version=='old':
                store.install(temporary)
                store.activate('old',check,check)
        code = "import os,sys,phaseone_update as u; s=u.Store(sys.argv[1],'ts1f-r414','aarch64'); "
        env = {**os.environ,'PYTHONPATH':str(Path(engine.__file__).resolve().parent), 'PYTHONDONTWRITEBYTECODE':'1'}
        def interrupt(action):
            result=subprocess.run([sys.executable,'-c',code+action,str(store.root),str(temporary)],
                                  env=env,check=False)
            self.assertEqual(result.returncode, 73)
        interrupt("s.install(sys.argv[2],progress=lambda *_:os._exit(73))")
        self.assertEqual(store.link('current'),'old')
        store.install(temporary)
        interrupt("s.activate('new',[sys.executable,'-c','pass'],[sys.executable,'-c','pass'],progress=lambda _:os._exit(73))")
        self.assertEqual(store.link('current'),'new')
        self.assertTrue(store.recover(manage_service=False))
        self.assertEqual(store.link('current'),'old')
        store.verify_release('old')
