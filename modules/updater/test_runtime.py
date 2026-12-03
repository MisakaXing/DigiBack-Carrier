import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

spec=importlib.util.spec_from_file_location('runtime',Path(__file__).with_name('check_runtime.py'))
r=importlib.util.module_from_spec(spec);spec.loader.exec_module(r)

class RuntimeTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.root=Path(self.tmp.name).resolve()
        self.release=self.root/'release';(self.release/'bin').mkdir(parents=True)
        (self.release/'bin/phaseone-viewer').write_text('binary')
        self.proc=self.root/'proc';(self.proc/'42').mkdir(parents=True)
        (self.proc/'42/exe').symlink_to(self.release/'bin/phaseone-viewer')
        (self.proc/'42/environ').write_bytes(b'DISPLAY=:0\0SECRET=never-emit\0XAUTHORITY=/run/auth\0')
        (self.proc/'42/cmdline').write_bytes(b'phaseone-viewer\0--paused\0')
    def tearDown(self):self.tmp.cleanup()
    def test_paused_process_identity_is_not_camera_ready(self):
        identity,env=r.process_identity(42,self.release,self.proc)
        self.assertTrue(identity['paused_argument']);self.assertEqual(env,{'DISPLAY':':0','XAUTHORITY':'/run/auth'})
        self.assertNotIn('SECRET',env)
    def test_wrong_or_deleted_binary_rejected(self):
        (self.proc/'42/exe').unlink();(self.proc/'42/exe').symlink_to('/old/phaseone-viewer')
        with self.assertRaises(r.HealthError):r.process_identity(42,self.release,self.proc)
        (self.proc/'42/exe').unlink();(self.proc/'42/exe').symlink_to(str(self.release/'bin/phaseone-viewer')+' (deleted)')
        with self.assertRaises(r.HealthError):r.process_identity(42,self.release,self.proc)
    def test_service_state_and_invalid_pid(self):
        for text in ['MainPID=0\nActiveState=active\nSubState=running\n','MainPID=42\nActiveState=failed\nSubState=failed\n']:
            with patch.object(r,'capture',return_value=subprocess.CompletedProcess([],0,text,'')):
                with self.assertRaises(r.HealthError):r.service_state('phaseone-ts1f.service')
        with patch.object(r,'capture',return_value=subprocess.CompletedProcess([],0,'MainPID=42\nActiveState=active\nSubState=running\n','')):
            self.assertEqual(r.service_state('phaseone-ts1f.service'),42)
    def test_x_failure_and_restart_fail_health(self):
        identity={'pid':42,'executable':str(self.release/'bin/phaseone-viewer'),'paused_argument':True}
        with patch.object(r,'service_state',return_value=42),patch.object(r,'process_identity',return_value=(identity,{'DISPLAY':':0'})),patch.object(r,'capture',side_effect=subprocess.CalledProcessError(1,['X'])):
            with self.assertRaises(subprocess.CalledProcessError):r.live_checks(self.release,'phaseone-ts1f.service')
        with patch.object(r,'service_state',side_effect=[42,43]),patch.object(r,'process_identity',return_value=(identity,{'DISPLAY':':0'})),patch.object(r,'capture'):
            with self.assertRaises(r.HealthError):r.live_checks(self.release,'phaseone-ts1f.service')
    def test_optimized_python_still_rejects_bad_catalog(self):
        exe=self.release/'bin/phaseone-raw';exe.write_text('#!'+sys.executable+'\nprint(\'{"schema_version":1,"factory_models":[]}\')\n');exe.chmod(0o755)
        p=subprocess.run([sys.executable,'-O',str(Path(__file__).with_name('check_release.py')),str(self.release)],capture_output=True,text=True)
        self.assertNotEqual(p.returncode,0);self.assertIn('unexpected camera catalog',p.stderr)
    def test_offline_does_not_call_systemd_or_display(self):
        with patch.object(sys,'argv',['check_runtime',str(self.release),'--offline']),patch.object(r,'module_checks',return_value={'ok':True,'wb_checked':True}),patch.object(r,'live_checks') as live:
            self.assertEqual(r.main(),0);live.assert_not_called()

if __name__=='__main__':unittest.main()
