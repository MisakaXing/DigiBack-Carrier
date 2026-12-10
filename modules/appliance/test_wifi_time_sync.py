import importlib.util
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("wifi_time_sync", Path(__file__).with_name("wifi-time-sync.py"))
sync = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sync)

SYNCHRONIZED = (
    "leap=00, stratum=3, reftime=eee74000.87654321 2026-11-25T04:00:00.00Z,\n"
    "peer=916, clock=eee74005.12345678 2026-11-25T04:00:05.00Z, offset=-0.132"
)


class WifiTimeSyncTest(unittest.TestCase):
    def test_recent_selected_peer_required(self):
        self.assertTrue(sync.ntp_synchronized(SYNCHRONIZED))
        for old, new in (("leap=00", "leap=11"), ("stratum=3", "stratum=16"),
                         ("peer=916", "peer=0"), ("eee74000", "eee72000"),
                         ("eee74000.87654321", "00000000.00000000"), ("-0.132", "10000")):
            with self.subTest(field=old):
                self.assertFalse(sync.ntp_synchronized(SYNCHRONIZED.replace(old, new)))

    def test_station_excludes_hotspot_and_other_interfaces(self):
        with patch.object(sync, "command", side_effect=["lan:802-3-ethernet\nhotspot:802-11-wireless", "shared", "disabled", "ap"]):
            self.assertFalse(sync.station_connected())
        with patch.object(sync, "command", side_effect=["station:802-11-wireless", "infrastructure"]):
            self.assertTrue(sync.station_connected())

    def test_ethernet_client(self):
        with patch.object(sync, "command", side_effect=["wired:802-3-ethernet", "auto"]):
            self.assertTrue(sync.station_connected())
        with patch.object(sync, "command", side_effect=["wired:802-3-ethernet", "disabled", "auto"]):
            self.assertTrue(sync.station_connected())

    def test_disabled_does_not_poll_or_write(self):
        with tempfile.TemporaryDirectory() as root:
            off = Path(root) / "disabled"
            off.touch()
            with patch.object(sync, "TIME_OFF", off), patch.object(sync, "command") as run:
                self.assertFalse(sync.synchronize(wait_seconds=0))
                run.assert_not_called()

    def test_preference_and_service_transitions(self):
        spec = importlib.util.spec_from_file_location("settings_service", Path(__file__).with_name("settings-service.py"))
        settings = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(settings)
        with tempfile.TemporaryDirectory() as root:
            off, policy = Path(root)/"disabled", Path(root)/"policy"
            with patch.object(settings, "TIME_OFF", off), patch.object(settings, "TIME_POLICY", policy), patch.object(settings.subprocess, "run") as run:
                with self.assertRaises(RuntimeError):
                    settings.auto_time()
                policy.touch()
                run.return_value.returncode = 0
                self.assertTrue(settings.auto_time()["enabled"])
                self.assertFalse(settings.auto_time({"enabled":False})["enabled"])
                self.assertEqual(run.call_args.args[0][1], "stop")
                self.assertFalse(settings.auto_time()["enabled"])
                run.return_value.returncode = 1
                run.return_value.stderr = "fixture error"
                with self.assertRaises(RuntimeError):
                    settings.auto_time({"enabled":True})
                self.assertFalse(settings.auto_time()["enabled"])
                run.return_value.returncode = 0
                self.assertTrue(settings.auto_time({"enabled":True})["enabled"])
                self.assertFalse(off.exists())

    def test_no_clock_write_without_ntp_or_wifi(self):
        with patch.object(sync, "station_connected", return_value=False), patch.object(sync, "command") as run:
            self.assertFalse(sync.synchronize(wait_seconds=0))
            run.assert_not_called()
        with patch.object(sync, "station_connected", return_value=True), patch.object(sync, "command") as run:
            run.return_value = SYNCHRONIZED.replace("leap=00", "leap=11")
            self.assertFalse(sync.synchronize(wait_seconds=0))
            run.assert_called_once_with("ntpq", "-n", "-c", sync.STATUS_QUERY)

    def test_rk809_written_in_utc_after_confirmed_network_time(self):
        with patch.object(sync, "station_connected", return_value=True), \
             patch.object(sync, "command", side_effect=[SYNCHRONIZED, ""]) as run, \
             patch.object(sync, "rk809_rtc", return_value=Path("/dev/rtc1")):
            self.assertTrue(sync.synchronize(wait_seconds=0))
            self.assertEqual(run.call_args.args, ("hwclock", "--systohc", "--utc", "--rtc", "/dev/rtc1"))


if __name__ == "__main__":
    unittest.main()
