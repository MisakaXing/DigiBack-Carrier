import importlib.util
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


SOURCE = Path(__file__).resolve().parents[1] / "modules" / "appliance" / "settings-service.py"
spec = importlib.util.spec_from_file_location("settings_service", SOURCE)
settings = importlib.util.module_from_spec(spec)
spec.loader.exec_module(settings)


class BoardSettingsTest(unittest.TestCase):
    def test_hotspot_dns_follows_the_wireless_interface(self):
        with tempfile.TemporaryDirectory() as work:
            config = Path(work) / "dnsmasq-shared.d" / "digiback-share.conf"
            with patch.object(settings, "HOTSPOT_DNS_CONF", config):
                self.assertTrue(settings.configure_hotspot_dns("wlan0"))
                self.assertEqual(config.read_text(), "local=/db.link/\ninterface-name=db.link,wlan0/4\n")
                self.assertFalse(settings.configure_hotspot_dns("wlan0"))
                self.assertTrue(settings.configure_hotspot_dns("wlx0123456789ab"))
                self.assertIn("interface-name=db.link,wlx0123456789ab/4", config.read_text())
                with self.assertRaises(ValueError):
                    settings.configure_hotspot_dns("wlan0\naddress=/")

    def test_manual_clock_sets_the_requested_second(self):
        with patch.object(settings.time, "clock_settime_ns") as write_clock:
            self.assertEqual(settings.set_system_clock({"unix_seconds": 1795174597}),
                             {"unix_seconds": 1795174597})
            write_clock.assert_called_once_with(settings.time.CLOCK_REALTIME, 1795174597000000000)
            for invalid in (None, True, "1795174597", 1795174597.5, -1, 10**12):
                with self.assertRaises(ValueError):
                    settings.set_system_clock({"unix_seconds": invalid})
            self.assertEqual(write_clock.call_count, 1)

    def test_uses_full_128_bit_chip_id(self):
        raw = "8217134e2639276eab179650132280e0"
        with patch.object(settings, "read", return_value=raw):
            result = settings.chip_id_base36()
            self.assertEqual(int(result, 36), int(raw, 16))
            self.assertGreater(len(result), 13)
        for unavailable in ("", "1", "0" * 32, "f" * 32, raw[:16]):
            with patch.object(settings, "read", return_value=unavailable):
                self.assertIsNone(settings.chip_id_base36())

    def test_distinguishes_gpu_load_from_frequency(self):
        def read_gpu(path):
            return "200000000" if path.name == "cur_freq" else "13@200000000Hz"
        with patch.object(settings, "read", side_effect=read_gpu):
            self.assertEqual(settings.gpu(), (200000000, 13))
        with patch.object(settings, "read", return_value="400000000"):
            self.assertEqual(settings.gpu(), (400000000, None))

    def test_factory_hotspot_password_matches_serial_suffix(self):
        old_default = "1M4HKQLEWWS63AB23CD4567"
        status = {"hotspot_ssid": settings.factory_hotspot_ssid("AB23CD4567"),
                  "hotspot_has_saved_password": False}
        with patch.object(settings, "chip_id_base36", return_value=old_default):
            self.assertEqual(settings.device_serial(), "AB23CD4567")
            self.assertEqual(settings.hotspot_credentials({}, status), ("DigiBack_Carrier_4567", "AB23CD4567"))
            status["hotspot_has_saved_password"] = True
            with patch.object(settings, "read", return_value=f"[wifi-security]\npsk={old_default}\n"):
                self.assertEqual(settings.hotspot_credentials({}, status), ("DigiBack_Carrier_4567", "AB23CD4567"))
            with patch.object(settings, "read", return_value="[wifi-security]\npsk=custom-password\n"):
                self.assertEqual(settings.hotspot_credentials({}, status), ("DigiBack_Carrier_4567", None))
                self.assertEqual(settings.hotspot_credentials({"password": "my-new-password"}, status),
                                 ("DigiBack_Carrier_4567", "my-new-password"))

    def test_legacy_hotspot_names_migrate_and_custom_names_remain(self):
        for name in (*settings.OLD_HOTSPOT_SSIDS, "Studio"):
            replies = [name, "saved-password", "enabled", "wlx0:wifi:disconnected", "", "yes", ""]
            with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                    patch.object(settings, "device_serial", return_value="AB23CD4567"), \
                    patch.object(settings, "nmcli", side_effect=replies):
                settings.profile_path(settings.HOTSPOT_UUID).touch()
                state = settings.wifi_status()
            self.assertEqual(state["hotspot_ssid"], "DigiBack_Carrier_4567" if name != "Studio" else name)
            self.assertEqual(state["hotspot_live_ssid"], name)
            self.assertEqual(state["hotspot_password"], "saved-password")

    def test_cpu_utilization_requires_two_valid_samples(self):
        self.assertEqual(settings.cpu_percent((100, 70), (150, 100)), 40)
        self.assertIsNone(settings.cpu_percent((100, 70), (150, 130)))
        self.assertIsNone(settings.cpu_percent(None, (150, 100)))

    def test_reports_enumerated_device_with_no_wifi_driver(self):
        replies = ["enabled", "lo:loopback:connected\nend1:ethernet:unavailable"]
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "usb_detected", return_value=True), \
                patch.object(settings, "nmcli", side_effect=replies):
            state = settings.wifi_status()
        self.assertTrue(state["usb_detected"])
        self.assertIsNone(state["interface"])
        self.assertFalse(state["hotspot_supported"])
        self.assertIn("内核", state["status"])

    def test_scan_decodes_nmcli_escape_and_selects_connected_ssid(self):
        replies = ["enabled", "wlx0:wifi:connected", "wlx0:other", "yes", r"工作室\:路由\\A",
                   r"工作室\:路由\\A:01\:23\:45\:67\:89\:AA:82:WPA2:*"]
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "nmcli", side_effect=replies) as nmcli:
            state = settings.wifi_status(rescan=True)
        self.assertEqual(state["connected_ssid"], "工作室:路由\\A")
        self.assertEqual(state["networks"][0]["bssid"], "01:23:45:67:89:AA")
        self.assertEqual(nmcli.call_args.args[-2:], ("--rescan", "yes"))

    def test_stale_scan_cannot_mark_a_disconnected_station_as_current(self):
        replies = ["enabled", "wlan0:wifi:disconnected", "", "yes", r"Saved:00\:00\:00\:00\:00\:01:80:WPA2:*"]
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "nmcli", side_effect=replies):
            state = settings.wifi_status()
        self.assertIsNone(state["connected_ssid"])
        self.assertNotIn("station_uuid", state)
        self.assertEqual(state["status"], "未连接")

    def test_identity_reports_runtime_addresses_of_active_wifi_client(self):
        devices = """GENERAL.DEVICE:eth0
GENERAL.TYPE:ethernet
GENERAL.STATE:100 (connected)
GENERAL.CON-UUID:ethernet
IP4.ADDRESS[1]:198.51.100.3/24

GENERAL.DEVICE:wlan1
GENERAL.TYPE:wifi
GENERAL.STATE:100 (connected)
GENERAL.CON-UUID:hotspot
IP4.ADDRESS[1]:10.42.0.1/24

GENERAL.DEVICE:wlan0
GENERAL.TYPE:wifi
GENERAL.STATE:100 (connected)
GENERAL.CON-UUID:station
IP4.ADDRESS[1]:192.0.2.10/24
IP4.GATEWAY:192.0.2.1
IP4.DNS[1]:192.0.2.53
IP4.DNS[2]:192.0.2.54
IP6.ADDRESS[1]:2001:db8::20/64
IP6.ADDRESS[2]:fe80::10/64
IP6.GATEWAY:fe80::1
IP6.DNS[1]:2001:db8::53"""
        profiles = ("802-11-wireless.ssid:Shared hotspot\n802-11-wireless.mode:ap",
                    "802-11-wireless.ssid:工作室:主网\n802-11-wireless.mode:infrastructure")
        with patch.object(settings, "wireless_identity", return_value={"model": "Fixture"}), \
                patch.object(settings, "nmcli", side_effect=[devices, *profiles]) as nmcli:
            self.assertEqual(settings.identity()["wireless"], {
                "model": "Fixture", "connection": {"ssid": "工作室:主网", "interface": "wlan0",
                    "ipv4": {"addresses": ["192.0.2.10/24"], "gateway": "192.0.2.1",
                             "dns": ["192.0.2.53", "192.0.2.54"]},
                    "ipv6": {"addresses": ["2001:db8::20/64", "fe80::10/64"], "gateway": "fe80::1",
                             "dns": ["2001:db8::53"]}}})
        self.assertEqual([call.args[-1] for call in nmcli.call_args_list], ["show", "hotspot", "station"])

    def test_identity_preserves_wireless_hardware_details_when_offline(self):
        offline = ("GENERAL.DEVICE:wlan0\nGENERAL.TYPE:wifi\nGENERAL.STATE:30 (disconnected)\n"
                   "GENERAL.CON-UUID:")
        for reply in (offline, RuntimeError("NetworkManager is not running")):
            with patch.object(settings, "wireless_identity", return_value={"model": "Fixture"}), \
                    patch.object(settings, "nmcli", side_effect=[reply]) as nmcli:
                self.assertEqual(settings.identity()["wireless"], {"model": "Fixture"})
            self.assertEqual(nmcli.call_count, 1)

    def test_ap_profile_does_not_weaken_security_and_escapes_credentials(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "wifi.nmconnection"
            blob = settings.keyfile(settings.HOTSPOT_UUID, "A;1", "wpa-psk", " pass\\word ",
                                    hotspot=True).decode("utf-8")
            self.assertIn("ssid=65;59;49;\n", blob)
            self.assertIn("psk=\\spass\\\\word\\s\n", blob)
            self.assertIn("key-mgmt=wpa-psk\nproto=rsn;\n", blob)
            self.assertIn("pairwise=ccmp;\ngroup=ccmp;\n", blob)
            self.assertIn("band=bg\nchannel=6\n", blob)
            self.assertIn("method=shared", blob)
            self.assertIn("autoconnect=false", blob)
            settings.write_profile(path, blob.encode("utf-8"))
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)

    def test_known_list_contains_station_ssids_without_passwords(self):
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)):
            settings.profile_path("1").write_bytes(settings.keyfile("1", "工作室:主网", "wpa-psk", "secret12", False))
            settings.profile_path("2").write_bytes(settings.keyfile("2", "Guest", "", "", False))
            settings.profile_path(settings.HOTSPOT_UUID).write_bytes(
                settings.keyfile(settings.HOTSPOT_UUID, "My hotspot", "wpa-psk", "secret34", True))
            self.assertEqual(settings.known_wifi_networks(), [
                {"ssid": "Guest", "security": ""}, {"ssid": "工作室:主网", "security": "wpa-psk"}])

    def test_wrong_password_has_a_distinct_error(self):
        with patch.object(settings, "activate_profile", side_effect=RuntimeError("Secrets were required, but not provided")):
            with self.assertRaisesRegex(settings.WifiCredentialsError, "重新输入密码"):
                settings.connect_station("profile", "wlan0", secure=True)
        with patch.object(settings, "activate_profile", side_effect=RuntimeError("The Wi-Fi network could not be found")):
            with self.assertRaisesRegex(RuntimeError, "could not be found"):
                settings.connect_station("profile", "wlan0", secure=True)

    def test_known_wifi_reconnects_without_replacing_saved_password(self):
        ssid = "Workshop"
        profile = str(settings.uuid.uuid5(settings.uuid.NAMESPACE_URL, "digiback-wifi:" + ssid))
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "activate_profile") as activate:
            path = settings.profile_path(profile)
            original = settings.keyfile(profile, ssid, "sae", "secret12", False)
            path.write_bytes(original)
            status = {"interface": "wlan0", "networks": [], "known_networks": settings.known_wifi_networks()}
            settings.wifi_connect(status, {"ssid": ssid})
            activate.assert_called_once_with(profile, "wlan0", None, "")
            self.assertEqual(path.read_bytes(), original)

    def test_explicit_hotspot_band_is_saved_without_changing_security(self):
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "HOTSPOT_RADIO_PROFILE", Path(work) / "hotspot-radio.json"), \
                patch.object(settings, "hotspot_credentials", return_value=("Hotspot", "password1")):
            self.assertEqual(settings.hotspot_radio_profile(), ("wpa-psk", ("bg", 6)))
            settings.HOTSPOT_RADIO_PROFILE.write_text('{"security":"sae","band":"a","channel":44}')
            self.assertIn(b"band=a\nchannel=44", settings.hotspot_keyfile({}, {}))
            for request, channel in settings.HOTSPOT_BANDS.items():
                profile = settings.hotspot_keyfile({}, {"band": request})
                settings.profile_path(settings.HOTSPOT_UUID).write_bytes(profile)
                self.assertIn(f"band={channel[0]}\nchannel={channel[1]}".encode(), settings.hotspot_keyfile({}, {}))
                self.assertIn(b"key-mgmt=sae\nproto=rsn;\npairwise=ccmp;\ngroup=ccmp;\npmf=3", profile)
            for band in (None, [], "6"):
                with self.assertRaisesRegex(ValueError, "频段"):
                    settings.hotspot_keyfile({}, {"band": band})

    def test_hotspot_has_priority_over_stale_wifi_intent_and_does_not_scan(self):
        replies = ["enabled", "wlan0:wifi:connected\nwlan1:wifi:connected",
                   f"wlan0:{settings.HOTSPOT_UUID}\nwlan1:stale-station", "yes"]
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "WIFI_INTENT", Path(work) / "wifi-intent"), \
                patch.object(settings, "nmcli", side_effect=replies), \
                patch.object(settings, "interface_address", return_value=("10.42.0.1", 24)), \
                patch.object(settings, "wifi_networks") as scan:
            settings.WIFI_INTENT.write_text("on")
            state = settings.wifi_status(rescan=True)
        self.assertTrue(state["hotspot_active"])
        self.assertFalse(state["wifi_enabled"])
        self.assertIsNone(state["connected_ssid"])
        self.assertNotIn("hotspot_sharing", state)
        scan.assert_not_called()

    def test_hotspot_turns_wifi_off_before_activating_ap(self):
        config = {"interface": "wlan0", "wifi_devices": ["wlan0", "wlan1"],
                  "hotspot_supported": True, "hotspot_active": False, "radio_enabled": True,
                  "wifi_enabled": True}
        active = {**config, "hotspot_active": True, "wifi_enabled": False}
        with patch.object(settings, "hotspot_keyfile", return_value=b"profile"), \
                patch.object(settings, "write_profile") as write, patch.object(settings, "configure_hotspot_dns"), \
                patch.object(settings, "wifi_status", return_value=active), patch.object(settings, "radio_on") as radio_on, \
                patch.object(settings, "wait_for_device") as wait, patch.object(settings, "activate_profile") as up, \
                patch.object(settings, "publish_hotspot", side_effect=lambda status: status), \
                patch.object(settings, "active_connections", return_value={"wlan0": "router"}), \
                patch.object(settings.time, "sleep") as settle, patch.object(settings, "nmcli") as nmcli:
            manager = unittest.mock.Mock()
            for name, method in (("nmcli", nmcli), ("settle", settle), ("radio_on", radio_on),
                                 ("wait", wait), ("hotspot", up), ("write", write)):
                manager.attach_mock(method, name)
            self.assertEqual(settings.hotspot_start(config, {}), active)
            self.assertEqual(manager.mock_calls, [
                unittest.mock.call.nmcli("device", "set", "wlan0", "autoconnect", "no"),
                unittest.mock.call.nmcli("device", "set", "wlan1", "autoconnect", "no"),
                unittest.mock.call.nmcli("device", "disconnect", "wlan0"),
                unittest.mock.call.settle(2), unittest.mock.call.radio_on(), unittest.mock.call.wait("wlan0"),
                unittest.mock.call.hotspot(settings.HOTSPOT_UUID, "wlan0", b"profile"),
                unittest.mock.call.write(settings.WIFI_INTENT, b"off")])

    def test_enabling_wifi_stops_hotspot_and_enables_saved_network_autoconnect(self):
        config = {"interface": "wlan0", "hotspot_active": True, "radio_enabled": True}
        with patch.object(settings, "nmcli") as nmcli, patch.object(settings, "radio_on"), \
                patch.object(settings, "wait_for_device"), patch.object(settings, "write_profile") as write:
            settings.wifi_enable(config)
            self.assertEqual(nmcli.call_args_list, [
                unittest.mock.call("connection", "down", "uuid", settings.HOTSPOT_UUID),
                unittest.mock.call("device", "set", "wlan0", "autoconnect", "yes")])
            write.assert_called_once_with(settings.WIFI_INTENT, b"on")

    def test_enabling_wifi_restores_hotspot_if_interface_fails(self):
        config = {"interface": "wlan0", "hotspot_active": True, "radio_enabled": True}
        with patch.object(settings, "nmcli"), patch.object(settings, "radio_on"), \
                patch.object(settings, "wait_for_device", side_effect=RuntimeError("wifi unavailable")), \
                patch.object(settings, "activate_profile") as activate:
            with self.assertRaisesRegex(RuntimeError, "wifi unavailable"):
                settings.wifi_enable(config)
            activate.assert_called_once_with(settings.HOTSPOT_UUID, "wlan0")

    def test_wifi_scan_and_connect_require_station_mode(self):
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "WIFI_LOCK", Path(work) / "wifi.lock"), \
                patch.object(settings, "wifi_status", return_value={
                    "interface": "wlan0", "hotspot_active": True, "wifi_enabled": False}) as state:
            for action in ("wifi-scan", "wifi-connect"):
                with self.assertRaisesRegex(RuntimeError, "请先开启 Wi-Fi"):
                    settings.wifi_action(action, {})
            self.assertEqual(state.call_args_list, [unittest.mock.call(), unittest.mock.call()])

    def test_failed_activation_restores_previous_profile(self):
        def nmcli(*args, **kwargs):
            if args[:3] == ("connection", "up", "uuid"):
                raise RuntimeError("wrong password")
            return ""
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "active_connections", return_value={}), \
                patch.object(settings, "nmcli", side_effect=nmcli):
            profile = settings.HOTSPOT_UUID
            path = settings.profile_path(profile)
            path.write_bytes(b"previous")
            with self.assertRaisesRegex(RuntimeError, "wrong password"):
                settings.activate_profile(profile, "wlan0", b"failed candidate")
            self.assertEqual(path.read_bytes(), b"previous")


if __name__ == "__main__":
    unittest.main()
