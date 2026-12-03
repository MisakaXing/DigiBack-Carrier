"""Regression for an ISO trial overriding the requested paused ExecStart."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('failure_guard',
    Path(__file__).resolve().parents[1]/'tools/ts1f-receive-failure-guard.py')
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)

class PausePriority(unittest.TestCase):
    def test_higher_iso_override_leaves_service_stopped(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            with patch.object(guard, 'PAUSE', root/'90-pause.conf'), \
                 patch.object(guard.subprocess, 'check_output', return_value='argv[]=/viewer --capture-iso 100'), \
                 patch.object(guard.subprocess, 'run') as run:
                self.assertFalse(guard.restart_paused_service(root/'record'))
                self.assertFalse(any('start' in call.args[0] for call in run.call_args_list))
                self.assertEqual(json.loads((root/'record').read_text())['state'],
                                 'stopped-pause-configuration-conflict')

    def test_confirmed_pause_can_show_ui(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            with patch.object(guard, 'PAUSE', root/'90-pause.conf'), \
                 patch.object(guard.subprocess, 'check_output', return_value='argv[]=/viewer --fullscreen --paused'), \
                 patch.object(guard.subprocess, 'run') as run:
                self.assertTrue(guard.restart_paused_service(root/'record'))
                self.assertTrue(any('start' in call.args[0] for call in run.call_args_list))
                self.assertEqual(json.loads((root/'record').read_text())['state'], 'paused')

if __name__ == '__main__':
    unittest.main()
