import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('updater', Path(__file__).with_name('phaseone_update.py'))
u = importlib.util.module_from_spec(spec); spec.loader.exec_module(u)

class UpdateTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.base = Path(self.tmp.name).resolve()
        self.source = self.base / 'source'
        (self.source / 'bin').mkdir(parents=True)
        (self.source / 'bin' / 'probe').write_text('import sys\nprint("checked")\nsys.exit(0)\n')
        (self.source / 'bin' / 'probe').chmod(0o755)
        self.store = u.Store(self.base / 'app', 'ts1f-r414', 'aarch64')
        self.check = [sys.executable, '{release}/bin/probe']
        self.fail = [sys.executable, '-c', 'raise SystemExit(9)']
    def tearDown(self): self.tmp.cleanup()
    def package(self, version='v1'):
        path = self.base / (version + '.tar.gz')
        u.pack(self.source, path, version, 'ts1f-r414', 'aarch64')
        return path
    def install(self, version='v1'):
        self.store.install(self.package(version)); return version
    def test_managed_install_preserves_system_free_space(self):
        package = self.package()
        required = (self.source / 'bin/probe').stat().st_size + u.UPDATE_FS_MARGIN
        with patch.object(u, 'MANAGED_APP', self.store.root):
            with patch.object(u.shutil, 'disk_usage') as usage:
                usage.return_value.free = u.SYSTEM_RESERVE + required - 1
                with self.assertRaisesRegex(u.UpdateError, '4 GiB'):
                    self.store.install(package)
                self.assertEqual(list(self.store.releases.iterdir()), [])
                usage.return_value.free += 1
                self.store.install(package)
        self.assertEqual(self.store.verify_release('v1')['release'], 'v1')
    def mutate_archive(self, name, transform):
        original = self.package(name)
        with tarfile.open(original, 'r:gz') as t:
            rows = [(m, t.extractfile(m).read()) for m in t]
        rows = transform(rows)
        path = self.base / (name + '-bad.tar.gz')
        with tarfile.open(path, 'w:gz', format=tarfile.USTAR_FORMAT) as t:
            for m, b in rows: t.addfile(m, io.BytesIO(b) if b is not None else None)
        return path
    def rejected(self, path):
        with self.assertRaises(u.UpdateError):
            self.store.install(path)
        self.assertFalse(any(self.store.releases.iterdir()))
    def test_roundtrip_activate_and_rollback(self):
        self.install(); self.install('v2')
        self.store.activate('v1', self.check, self.check)
        self.store.activate('v2', self.check, self.check)
        self.assertEqual(self.store.link('previous'), 'v1')
        self.store.rollback(self.check, self.check)
        self.assertEqual(self.store.link('current'), 'v1')
        self.assertEqual(self.store.link('previous'), 'v2')
    def test_failed_selfcheck_never_switches(self):
        self.install(); self.install('v2'); self.store.activate('v1', self.check, self.check)
        with self.assertRaises(u.UpdateError): self.store.activate('v2', self.fail, self.check)
        self.assertEqual(self.store.link('current'), 'v1')
        self.assertFalse(self.store.transaction.exists())
    def test_failed_health_restores_both_links(self):
        self.install(); self.install('v2'); self.install('v3')
        self.store.activate('v1', self.check, self.check); self.store.activate('v2', self.check, self.check)
        with self.assertRaises(u.UpdateError): self.store.activate('v3', self.check, self.fail)
        self.assertEqual(self.store.link('current'), 'v2'); self.assertEqual(self.store.link('previous'), 'v1')
    def test_interrupted_switch_recovered_from_journal(self):
        self.install(); self.install('v2'); self.store.activate('v1', self.check, self.check)
        u.atomic_json(self.store.transaction, dict(old='v1', previous=None, new='v2', service=None))
        self.store.switch('previous', 'v1'); self.store.switch('current', 'v2')
        with self.assertRaises(u.UpdateError): self.store.install(self.package('v3'))
        self.assertTrue(self.store.recover())
        self.assertEqual(self.store.link('current'), 'v1'); self.assertIsNone(self.store.link('previous'))
    def test_interruption_before_current_switch(self):
        self.install(); self.install('v2'); self.store.activate('v1', self.check, self.check)
        u.atomic_json(self.store.transaction, dict(old='v1', previous=None, new='v2', service=None))
        self.store.switch('previous', 'v1'); self.store.recover()
        self.assertEqual(self.store.link('current'), 'v1'); self.assertIsNone(self.store.link('previous'))
    def test_hash_corruption_leaves_no_release(self):
        def change(rows):
            m, b = rows[1]; rows[1] = (m, b'x' * len(b)); return rows
        self.rejected(self.mutate_archive('bad', change))
    def test_duplicate_member(self):
        self.rejected(self.mutate_archive('dup', lambda rows: rows + [rows[1]]))
    def test_missing_file(self):
        self.rejected(self.mutate_archive('missing', lambda rows: rows[:1]))
    def test_traversal_and_absolute_paths(self):
        for i, name in enumerate(['../escape', '/tmp/escape', 'bin/../escape', 'bin//escape']):
            def change(rows): rows[1][0].name = name; return rows
            self.rejected(self.mutate_archive('path'+str(i), change))
        self.assertFalse((self.base / 'escape').exists())
    def test_links_are_rejected(self):
        for i, typ in enumerate([tarfile.SYMTYPE, tarfile.LNKTYPE]):
            def change(rows):
                rows[1][0].type = typ; rows[1][0].linkname='/tmp/escape'; rows[1][0].size=0
                rows[1] = (rows[1][0], None); return rows
            self.rejected(self.mutate_archive('link'+str(i), change))
    def test_special_and_setuid(self):
        def change(rows): rows[1][0].mode=0o4755; return rows
        self.rejected(self.mutate_archive('suid', change))
        def special(rows): rows[1][0].type=tarfile.FIFOTYPE; rows[1][0].size=0; rows[1]=(rows[1][0],None); return rows
        self.rejected(self.mutate_archive('fifo', special))
    def test_target_and_size_limits(self):
        path = self.package()
        with self.assertRaises(u.UpdateError): u.inspect_package(path, 'rockpi', 'aarch64')
        with self.assertRaises(u.UpdateError): u.inspect_package(path, 'ts1f-r414', 'x86_64')
        with patch.object(u, 'MAX_EXPANDED', 8):
            self.rejected(path)
        with patch.object(u, 'MAX_ARCHIVE', 8):
            self.rejected(path)
    def test_release_immutable_and_tamper_detected(self):
        path=self.package(); self.store.install(path)
        with self.assertRaises(u.UpdateError): self.store.install(path)
        (self.store.releases/'v1/bin/probe').write_text('changed')
        with self.assertRaises(u.UpdateError): self.store.activate('v1', self.check, self.check)
        self.assertIsNone(self.store.link('current'))
    def test_lock_and_symlink_root(self):
        with self.store.lock():
            with self.assertRaises(u.UpdateError):
                with self.store.lock(): pass
        (self.base/'alias').symlink_to(self.store.root)
        with self.assertRaises(u.UpdateError): u.Store(self.base/'alias', 'ts1f-r414', 'aarch64')
    def test_no_external_current_link(self):
        (self.store.root/'current').symlink_to('/etc')
        with self.assertRaises(u.UpdateError): self.store.link('current')
    def test_service_failure_rolls_back(self):
        self.install(); self.install('v2'); self.store.activate('v1', self.check, self.check)
        calls=[]
        def service(name, action):
            calls.append(action)
            if action=='start': raise u.UpdateError('failed start')
        with patch.object(u, 'service_action', service):
            with self.assertRaises(u.UpdateError): self.store.activate('v2', self.check, self.check, 'phaseone-camera.service')
        self.assertEqual(calls, ['stop','start','restart']); self.assertEqual(self.store.link('current'),'v1')
    def test_boot_recovery_does_not_start_ordered_service(self):
        self.install(); self.install('v2'); self.store.activate('v1', self.check, self.check)
        u.atomic_json(self.store.transaction, dict(old='v1', previous=None, new='v2', service='phaseone-camera.service'))
        self.store.switch('current', 'v2')
        with patch.object(u, 'service_action') as action:
            self.store.recover(manage_service=False)
            action.assert_not_called()
        self.assertEqual(self.store.link('current'),'v1')
    def test_corrupt_new_release_does_not_prevent_recovery(self):
        self.install(); self.install('v2'); self.store.activate('v1', self.check, self.check)
        u.atomic_json(self.store.transaction, dict(old='v1', previous=None, new='v2', service=None))
        self.store.switch('current','v2')
        (self.store.releases/'v2/bin/probe').write_text('corrupt candidate')
        self.store.recover()
        self.assertEqual(self.store.link('current'),'v1')
    def test_first_install_failed_health_removes_current(self):
        self.install()
        with self.assertRaises(u.UpdateError): self.store.activate('v1',self.check,self.fail)
        self.assertIsNone(self.store.link('current'))
        self.assertFalse(self.store.transaction.exists())
    def test_failed_rollback_keeps_journal(self):
        self.install(); self.install('v2'); self.store.activate('v1',self.check,self.check)
        with patch.object(u,'service_action',side_effect=u.UpdateError('systemd unavailable')):
            with self.assertRaises(u.UpdateError): self.store.activate('v2',self.check,self.check,'phaseone-ts1f.service')
        self.assertEqual(self.store.link('current'),'v1')
        self.assertTrue(self.store.transaction.exists())
        self.store.recover(manage_service=False)
    def test_untrusted_store_permissions(self):
        self.store.root.chmod(0o777)
        with self.assertRaises(u.UpdateError): u.Store(self.store.root,'ts1f-r414','aarch64')
        self.store.root.chmod(0o755)
        self.store.releases.chmod(0o775)
        with self.assertRaises(u.UpdateError): u.Store(self.store.root,'ts1f-r414','aarch64')
    def test_special_manifest_transaction_and_lock(self):
        self.install()
        manifest=self.store.releases/'v1/manifest.json'
        manifest.unlink(); os.mkfifo(manifest)
        with self.assertRaises(u.UpdateError): self.store.verify_release('v1')
        os.mkfifo(self.store.transaction)
        with self.assertRaises(u.UpdateError): self.store.recover()
        os.mkfifo(self.store.root/'.update.lock')
        with self.assertRaises(u.UpdateError):
            with self.store.lock(): pass
    def test_manifest_integer_and_duplicate_boundaries(self):
        m=u.inspect_package(self.package(),'ts1f-r414','aarch64')
        import copy
        for bad in [True,False,-1,2**128,1.0,'1',None]:
            changed=copy.deepcopy(m); changed['files'][0]['size']=bad
            with self.assertRaises(u.UpdateError): u.validate_manifest(changed,'ts1f-r414','aarch64')
        for bad in [True,1.0,'1',None,2**128]:
            changed=copy.deepcopy(m); changed['schema_version']=bad
            with self.assertRaises(u.UpdateError): u.validate_manifest(changed,'ts1f-r414','aarch64')
        with self.assertRaises(u.UpdateError): u.load_json('{'+'"release":"a","release":"b"'+'}')
        with self.assertRaises(u.UpdateError): u.load_json('['*2000+'0'+']'*2000)
    def test_selfcheck_mutation_rejected_before_switch(self):
        self.install()
        def modify(*_): (self.store.releases/'v1/bin/probe').write_text('mutated')
        with patch.object(u,'run_check',side_effect=modify):
            with self.assertRaises(u.UpdateError): self.store.activate('v1',self.check,self.check)
        self.assertIsNone(self.store.link('current'))
    def test_huge_extension_rejected_before_body(self):
        import gzip
        for typ in [tarfile.XHDTYPE,tarfile.XGLTYPE,tarfile.GNUTYPE_LONGNAME,tarfile.GNUTYPE_SPARSE]:
            header=tarfile.TarInfo('extension');header.type=typ;header.size=2**40;header.mode=0o644
            path=self.base/'extension.tar.gz'
            path.write_bytes(gzip.compress(header.tobuf(format=tarfile.GNU_FORMAT)))
            self.rejected(path)
    def test_nonzero_and_unbounded_trailer_rejected(self):
        import gzip
        packed=self.package();original=gzip.decompress(packed.read_bytes())
        for tail in [b'X',b'\x00'*10241]:
            path=self.base/'trailer.tar.gz';path.write_bytes(gzip.compress(original+tail));self.rejected(path)
    def test_invalid_health_argv_precedes_service_stop(self):
        self.install()
        with patch.object(u,'service_action') as service:
            with self.assertRaises(u.UpdateError):self.store.activate('v1',self.check,[1], 'phaseone-ts1f.service')
            service.assert_not_called()
        self.assertFalse(self.store.transaction.exists())
    def test_package_has_no_commands(self):
        m=u.inspect_package(self.package(),'ts1f-r414','aarch64')
        m['install_script']='evil'
        with self.assertRaises(u.UpdateError): u.validate_manifest(m,'ts1f-r414','aarch64')
    def test_source_symlink_rejected(self):
        (self.source/'bin/link').symlink_to('/etc/passwd')
        with self.assertRaises(u.UpdateError): self.package()

if __name__=='__main__': unittest.main()
