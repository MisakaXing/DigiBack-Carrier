import importlib.util
import subprocess
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch


SOURCE = Path(__file__).resolve().parents[1] / "modules" / "appliance" / "settings-service.py"
spec = importlib.util.spec_from_file_location("settings_service", SOURCE)
settings = importlib.util.module_from_spec(spec)
spec.loader.exec_module(settings)


BOARD_PHY = (
    "Wiphy phy7\n\tSupported interface modes:\n\t\t * managed\n\t\t * AP\n"
    "\tBand 1:\n\t\tFrequencies:\n"
    + "".join(f"\t\t\t* {2407 + 5 * channel} MHz [{channel}] (20.0 dBm)\n" for channel in range(1, 12))
    + "\tBand 2:\n\t\tFrequencies:\n\t\t\t* 5180 MHz [36] (20.0 dBm)\n"
)


def board_iw(args, **kwargs):
    if args == ["iw", "dev", "wlan0", "info"]:
        output = "Interface wlan0\n\twiphy 7\n"
    elif args == ["iw", "phy", "phy7", "info"]:
        output = BOARD_PHY
    else:
        raise AssertionError(f"Unexpected command: {args}")
    return subprocess.CompletedProcess(args, 0, output, "")


class BoardSettingsTest(unittest.TestCase):
    def test_emmc_identity_ignores_sd_and_reports_worst_available_life_band(self):
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "BLOCK_DEVICES", Path(work)):
            root = Path(work)
            for name, card_type, removable in (("mmcblk0", "SD", "1"), ("mmcblk1", "MMC", "1"),
                                                ("mmcblk2boot0", "MMC", "0"), ("mmcblk2", "MMC", "0")):
                dev = root / name
                card = dev / "device"
                card.mkdir(parents=True)
                (card / "type").write_text(card_type)
                (dev / "removable").write_text(removable)
                (dev / "size").write_text("2" if name == "mmcblk2" else "1")
            card = root / "mmcblk2" / "device"
            (card / "name").write_text("FixtureMMC\n")
            (card / "pre_eol_info").write_text("0x02\n")
            for codes, expected_range, exceeded in (("0x01 0x02", [80, 90], False),
                    ("0x0a 0x00", [0, 10], False), ("0x0a 0x0b", None, True),
                    ("0x00 0xff", None, False), ("malformed 0x01", [90, 100], False)):
                with self.subTest(codes=codes):
                    (card / "life_time").write_text(codes)
                    capacity, emmc = settings.emmc_identity()
                    self.assertEqual(capacity, 1024)
                    self.assertEqual(emmc, {"model": "FixtureMMC", "remaining_percent": expected_range,
                                           "life_exceeded": exceeded, "reserve_state": "warning"})
            (card / "life_time").unlink()
            self.assertIsNone(settings.emmc_identity()[1]["remaining_percent"])
            (card / "type").write_text("SD")
            self.assertEqual(settings.emmc_identity(), (None, {}))

    def test_single_emmc_identity_across_models_and_capacities(self):
        for name, model, capacity in (("mmcblk0", "MMC032", 32), ("mmcblk12", "MMC256", 256)):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as work, \
                    patch.object(settings, "BLOCK_DEVICES", Path(work)):
                disk = Path(work) / name
                card = disk / "device"
                card.mkdir(parents=True)
                (card / "type").write_text("MMC")
                (card / "name").write_text(model)
                (disk / "removable").write_text("0")
                (disk / "size").write_text(str(capacity * 10**9 // 512))
                size, emmc = settings.emmc_identity()
                self.assertEqual(size, capacity * 10**9)
                self.assertEqual(emmc["model"], model)
                self.assertIsNone(emmc["remaining_percent"])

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

    def test_enabling_wifi_uses_managed_adapter_from_radio_off_through_disconnected(self):
        interface = "wlx0123456789ab"
        radio = "disabled"

        def cli(*args, **kwargs):
            nonlocal radio
            if args == ("radio", "wifi"):
                return radio
            if args == ("radio", "wifi", "on"):
                radio = "enabled"
                return ""
            if args == ("-t", "-f", "DEVICE,TYPE,STATE", "device", "status"):
                state = "disconnected" if radio == "enabled" else "unavailable"
                return (f"lo:loopback:connected (externally)\n{interface}:wifi:{state}\n"
                        f"p2p-dev-{interface}:wifi-p2p:disconnected\np2p0:wifi:unmanaged")
            if args == ("-t", "-f", "DEVICE,UUID", "connection", "show", "--active"):
                return "lo:loopback"
            if args == ("-g", "WIFI-PROPERTIES.AP", "device", "show", interface):
                return "yes"
            if args == ("-g", "GENERAL.STATE", "device", "show", interface):
                return "30 (disconnected)"
            if args == ("device", "set", interface, "autoconnect", "yes"):
                return ""
            self.fail(f"Unexpected nmcli call: {args}")

        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "HOTSPOT_RADIO_PROFILE", Path(work) / "radio.json"), \
                patch.object(settings, "WIFI_INTENT", Path(work) / "intent"), \
                patch.object(settings, "WIFI_LOCK", Path(work) / "lock"), \
                patch.object(settings, "HOTSPOT_INTERFACE", Path(work) / "hotspot"), \
                patch.object(settings, "device_serial", return_value=None), \
                patch.object(settings, "usb_detected", return_value=True), \
                patch.object(settings, "nmcli", side_effect=cli) as nmcli, \
                patch.object(settings, "wifi_networks", return_value=[]) as scan:
            off = settings.wifi_status()
            self.assertEqual(off["interface"], interface)
            self.assertEqual(off["wifi_devices"], [interface])
            self.assertEqual(off["device_state"], "unavailable")
            self.assertFalse(off["wifi_enabled"])
            self.assertEqual(off["status"], "Wi-Fi 已关闭")
            scan.assert_not_called()

            station = settings.wifi_action("wifi-radio", {"enabled": True, "_expected_mode": "off"})
            self.assertEqual(station["interface"], interface)
            self.assertEqual(station["wifi_devices"], [interface])
            self.assertEqual(station["device_state"], "disconnected")
            self.assertTrue(station["wifi_enabled"])
            self.assertEqual(station["status"], "未连接")
            scan.assert_called_once_with(interface, False)
            self.assertEqual(settings.WIFI_INTENT.read_bytes(), b"on")
            self.assertEqual([call.args for call in nmcli.call_args_list if call.args[:2] == ("device", "set")],
                             [("device", "set", interface, "autoconnect", "yes")])

    def test_only_unmanaged_and_p2p_devices_have_no_controllable_interface(self):
        replies = ["enabled", "p2p0:wifi:unmanaged\np2p-dev-wlan0:wifi-p2p:disconnected", ""]
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "WIFI_INTENT", Path(work) / "intent"), \
                patch.object(settings, "nmcli", side_effect=replies), \
                patch.object(settings, "hotspot_capability") as capability, \
                patch.object(settings, "wifi_networks") as scan:
            status = settings.wifi_status()
        self.assertIsNone(status["interface"])
        self.assertEqual(status["wifi_devices"], [])
        self.assertFalse(status["hotspot_supported"])
        self.assertNotIn("role_unverified", status)
        capability.assert_not_called()
        scan.assert_not_called()

    def test_active_managed_adapter_takes_priority_over_disconnected_wlan0(self):
        devices = "wlan0:wifi:disconnected\nwlx0:wifi:connected\np2p0:wifi:unmanaged"
        replies = ["enabled", devices, "wlx0:station", "infrastructure", "yes", "Studio", ""]
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "WIFI_INTENT", Path(work) / "intent"), \
                patch.object(settings, "nmcli", side_effect=replies) as nmcli:
            status = settings.wifi_status()
        self.assertEqual(status["wifi_devices"], ["wlan0", "wlx0"])
        self.assertEqual(status["interface"], "wlx0")
        self.assertEqual(status["station_uuid"], "station")
        self.assertEqual(status["connected_ssid"], "Studio")
        self.assertIn("wlx0", nmcli.call_args.args)

    def test_scan_decodes_nmcli_escape_and_selects_connected_ssid(self):
        replies = ["enabled", "wlx0:wifi:connected", "wlx0:other", "infrastructure", "yes", r"工作室\:路由\\A",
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
            self.assertEqual(settings.hotspot_configuration({}), ("sae", ("a", 44)))
            for request, band in settings.HOTSPOT_BANDS.items():
                data = {"band": request}
                mode, channel = settings.hotspot_configuration(data)
                profile = settings.hotspot_keyfile({}, data, mode, channel)
                settings.profile_path(settings.HOTSPOT_UUID).write_bytes(profile)
                self.assertEqual(settings.hotspot_configuration({}), (mode, channel))
                self.assertIn(f"band={band}\n".encode(), profile)
                self.assertIn(b"key-mgmt=sae\nproto=rsn;\npairwise=ccmp;\ngroup=ccmp;\npmf=3", profile)
            for band in (None, [], "6"):
                with self.assertRaisesRegex(ValueError, "频段"):
                    settings.hotspot_configuration({"band": band})

    def test_hotspot_has_priority_over_stale_wifi_intent_and_does_not_scan(self):
        replies = ["enabled", "wlan0:wifi:connected\nwlan1:wifi:connected",
                   f"wlan0:{settings.HOTSPOT_UUID}\nwlan1:stale-station", "infrastructure"]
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
        devices = ("wlan0:wifi:connected\nwlan1:wifi:disconnected\n"
                   "p2p0:wifi:unmanaged\np2p-dev-wlan0:wifi-p2p:disconnected")
        replies = ["enabled", devices, "wlan0:router", "infrastructure", "yes", "Studio", ""]
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "WIFI_INTENT", Path(work) / "intent"), \
                patch.object(settings, "nmcli", side_effect=replies):
            config = settings.wifi_status()
        active = {**config, "hotspot_active": True, "hotspot_interface": "wlan0", "wifi_enabled": False}
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "NET_DEVICES", Path(work)), patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "HOTSPOT_RADIO_PROFILE", Path(work) / "radio.json"), \
                patch.object(settings.subprocess, "run", side_effect=board_iw) as iw, \
                patch.object(settings, "hotspot_keyfile", return_value=b"profile"), \
                patch.object(settings, "write_profile") as write, patch.object(settings, "configure_hotspot_dns"), \
                patch.object(settings, "wifi_status", return_value=active), patch.object(settings, "radio_on") as radio_on, \
                patch.object(settings, "wait_for_device") as wait, patch.object(settings, "activate_profile") as up, \
                patch.object(settings, "publish_hotspot", side_effect=lambda status: status), \
                patch.object(settings, "active_connections", return_value={"wlan0": "router"}), \
                patch.object(settings.time, "sleep") as settle, patch.object(settings, "nmcli") as nmcli:
            nmcli.return_value = "yes"
            manager = unittest.mock.Mock()
            for name, method in (("iw", iw), ("nmcli", nmcli), ("settle", settle), ("radio_on", radio_on),
                                 ("wait", wait), ("hotspot", up), ("write", write)):
                manager.attach_mock(method, name)
            self.assertEqual(settings.hotspot_start(config, {}), active)
            self.assertEqual([index for index, call in enumerate(manager.mock_calls) if call[0] == "iw"],
                             [0, 1, 10, 11])
            self.assertEqual([call for call in manager.mock_calls if call[0] != "iw"], [
                unittest.mock.call.nmcli("-g", "GENERAL.AUTOCONNECT", "device", "show", "wlan0"),
                unittest.mock.call.nmcli("-g", "GENERAL.AUTOCONNECT", "device", "show", "wlan1"),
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
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "NET_DEVICES", Path(work)), patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings.subprocess, "run", side_effect=board_iw), \
                patch.object(settings, "nmcli") as nmcli, patch.object(settings, "radio_on"), \
                patch.object(settings, "wait_for_device", side_effect=RuntimeError("wifi unavailable")), \
                patch.object(settings, "write_profile"):
            settings.profile_path(settings.HOTSPOT_UUID).write_text("[wifi]\nband=bg\nchannel=6\n")
            with self.assertRaisesRegex(RuntimeError, "wifi unavailable"):
                settings.wifi_enable(config)
            nmcli.assert_called_with("connection", "up", "uuid", settings.HOTSPOT_UUID, "ifname", "wlan0", wait=14)

    def test_wifi_scan_and_connect_require_station_mode(self):
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "WIFI_LOCK", Path(work) / "wifi.lock"), \
                patch.object(settings, "wifi_status", return_value={
                    "interface": "wlan0", "hotspot_active": True, "wifi_enabled": False}) as state:
            for action in ("wifi-scan", "wifi-connect"):
                with self.assertRaisesRegex(RuntimeError, "请先开启 Wi-Fi"):
                    settings.wifi_action(action, {})
            self.assertEqual(state.call_args_list, [unittest.mock.call(), unittest.mock.call()])

    def test_live_station_overrides_stale_off_intent(self):
        for mode in ("infrastructure", ""):
            replies = ["enabled", "wlan0:wifi:connected", "wlan0:fixture", mode, "yes", "Studio Wi-Fi", ""]
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as work, \
                    patch.object(settings, "PROFILES", Path(work)), \
                    patch.object(settings, "WIFI_INTENT", Path(work) / "intent"), \
                    patch.object(settings, "nmcli", side_effect=replies):
                settings.WIFI_INTENT.write_text("off")
                state = settings.wifi_status()
                self.assertEqual(settings.wireless_mode(state), "station")
                self.assertEqual(state["station_uuid"], "fixture")

    def test_unrelated_profile_is_not_identified_as_station(self):
        for mode in ("ap", "mesh", RuntimeError("unavailable")):
            replies = ["enabled", "wlan0:wifi:connected", "wlan0:someone-else", mode, "yes"]
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as work, patch.object(settings,"PROFILES",Path(work)), \
                    patch.object(settings,"WIFI_INTENT",Path(work)/"intent"), patch.object(settings,"nmcli",side_effect=replies):
                settings.WIFI_INTENT.write_text("off")
                state=settings.wifi_status()
                self.assertFalse(state["wifi_enabled"])
                self.assertTrue(state["role_unverified"])
                self.assertEqual(settings.wireless_mode(state),"external")

    def test_externally_active_wifi_blocks_mutations_even_with_station_intent(self):
        for device_state, mode in (("connected (externally)", None), ("unmanaged", None),
                                   ("connected", "ap"), ("connected", RuntimeError("unavailable"))):
            devices = f"wlan0:wifi:disconnected\nwlx0:wifi:{device_state}"
            for action in ("wifi-radio", "wifi-connect", "hotspot-start", "wifi-off-all"):
                if action == "wifi-off-all":
                    replies = [devices, "wlx0:external"]
                else:
                    replies = ["enabled", devices, "wlx0:external"]
                if device_state == "connected":
                    replies.append(mode)
                if action != "wifi-off-all":
                    replies.append("yes")
                with self.subTest(state=device_state, mode=mode, action=action), tempfile.TemporaryDirectory() as work, \
                        patch.object(settings, "PROFILES", Path(work)), \
                        patch.object(settings, "WIFI_LOCK", Path(work) / "lock"), \
                        patch.object(settings, "WIFI_INTENT", Path(work) / "intent"), \
                        patch.object(settings, "nmcli", side_effect=replies) as nmcli, \
                        patch.object(settings, "write_profile") as write:
                    settings.WIFI_INTENT.write_text("on")
                    with self.assertRaisesRegex(RuntimeError, "无法确认其模式"):
                        settings.wifi_action(action, {"enabled": False})
                    self.assertEqual(nmcli.call_count, len(replies))
                    write.assert_not_called()

    def test_shutdown_disables_radio_without_a_controllable_interface(self):
        devices = "p2p0:wifi:unmanaged"
        replies = [devices, "", "", "disabled", devices, ""]
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings, "WIFI_LOCK", Path(work) / "lock"), \
                patch.object(settings, "WIFI_INTENT", Path(work) / "intent"), \
                patch.object(settings, "HOTSPOT_INTERFACE", Path(work) / "hotspot"), \
                patch.object(settings, "nmcli", side_effect=replies) as nmcli:
            settings.WIFI_INTENT.write_text("on")
            settings.HOTSPOT_INTERFACE.touch()
            status = settings.wifi_action("wifi-off-all", {})
            self.assertEqual(nmcli.call_args_list[2].args, ("radio", "wifi", "off"))
            self.assertFalse(status["radio_enabled"])
            self.assertFalse(status["wifi_enabled"])
            self.assertIsNone(status["interface"])
            self.assertEqual(settings.WIFI_INTENT.read_bytes(), b"off")
            self.assertFalse(settings.HOTSPOT_INTERFACE.exists())

    def test_role_precondition_is_rechecked_under_lock(self):
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "WIFI_LOCK", Path(work) / "lock"):
            for action, actual, requested in (("hotspot-start", "station", "off"), ("wifi-radio", "hotspot", "off"),
                                            ("hotspot-stop", "off", "hotspot"), ("wifi-radio", "off", "station")):
                status = {"interface": "wlan0", "wifi_enabled": actual == "station", "hotspot_active": actual == "hotspot"}
                with self.subTest(actual=actual, requested=requested), patch.object(settings, "wifi_status", return_value=status), \
                        patch.object(settings, "nmcli") as nm, patch.object(settings, "hotspot_start") as ap:
                    with self.assertRaisesRegex(RuntimeError, "状态后重试"):
                        settings.wifi_action(action, {"enabled": True, "_expected_mode": requested})
                    nm.assert_not_called()
                    ap.assert_not_called()

    def test_ap_capability_uses_only_own_phy_and_exact_mode(self):
        from unittest.mock import Mock
        with patch.object(settings, "nmcli", return_value="no"), patch.object(settings, "read", return_value="phy7"):
            for text, expected in (("Supported interface modes:\n   * managed\n   * AP\n", "supported"),
                                   ("Supported interface modes:\n   * AP/VLAN\n   * managed\n", "unsupported"),
                                   ("Supported interface modes:\n   * managed\nvalid interface combinations:\n   * AP\n", "unsupported")):
                with patch.object(settings.subprocess, "run", return_value=Mock(stdout=text)) as run:
                    self.assertEqual(settings.hotspot_capability("wlan0", False, True), expected)
                    self.assertEqual(run.call_args.args[0], ["iw", "phy", "phy7", "info"])
        with patch.object(settings, "nmcli", side_effect=RuntimeError), patch.object(settings, "read", return_value=""), \
                patch.object(settings.subprocess, "run") as run:
            self.assertEqual(settings.hotspot_capability("wlan0", False, False), "unknown")
            self.assertEqual(settings.hotspot_capability("wlan0", True, True), "supported")
            run.assert_not_called()

    def test_hotspot_eligibility_uses_declared_frequencies_and_wrapped_flags(self):
        info = """Wiphy phy7
    Band 1:
        Frequencies:
            * 2412 MHz [1] (disabled)
            * 2437 MHz [6] (20.0 dBm)
                (no
                 IR)
            * 2457 MHz [10] (20.0 dBm) (passive scanning)
            * 2462 MHz [11] (20.0 dBm) (no HT40+)
    Band 2:
        Frequencies:
            * 5180 MHz [36] (20.0 dBm)
            * 5200 MHz [40] (20.0 dBm) (no-20MHz)
            * 5220 MHz [44] (20.0 dBm)
                (indoor only)
            * 5240 MHz [48] (20.0 dBm)
                DFS state: usable
            * 5260 MHz [52] (20.0 dBm) (radar detection)
            * 5745 MHz [149] (20.0 dBm)
    Band 4:
        Frequencies:
            * 5955 MHz [1] (20.0 dBm)
            * 5975 MHz [5] (20.0 dBm)
            * 6175 MHz [45] (20.0 dBm)
    Valid interface combinations:
        * 5805 MHz [161] (20.0 dBm)
"""
        self.assertEqual(settings.eligible_hotspot_channels(info, "bg"), {11})
        self.assertEqual(settings.eligible_hotspot_channels(info, "a"), {36, 149})

    def test_channel_selection_is_per_interface_and_prefers_eligible_saved_channel(self):
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "NET_DEVICES", Path(work)):
            phy_name = Path(work) / "wlan1" / "phy80211" / "name"
            phy_name.parent.mkdir(parents=True)
            phy_name.write_text("phy8\n")
            def iw(args, **kwargs):
                self.assertEqual(kwargs["env"]["LC_ALL"], "C")
                self.assertLessEqual(kwargs["timeout"], 3)
                self.assertTrue(kwargs["check"])
                if args == ["iw", "phy", "phy8", "info"]:
                    return subprocess.CompletedProcess(args, 0, BOARD_PHY.replace(
                        "* 5180 MHz [36] (20.0 dBm)", "* 5200 MHz [40] (20.0 dBm)\n"
                        "\t\t\t* 5220 MHz [44] (20.0 dBm)"), "")
                return board_iw(args, **kwargs)
            with patch.object(settings.subprocess, "run", side_effect=iw):
                self.assertEqual(settings.select_hotspot_channel("wlan0", ("a", 44)), ("a", 36))
                self.assertEqual(settings.select_hotspot_channel("wlan1", ("a", 44)), ("a", 44))
                self.assertEqual(settings.select_hotspot_channel("wlan1", ("a", None)), ("a", 40))
                self.assertEqual(settings.select_hotspot_channel("wlan0", ("bg", 3)), ("bg", 3))
                self.assertEqual(settings.select_hotspot_channel("wlan0", ("bg", 13)), ("bg", 6))

    def test_missing_or_ineligible_channel_data_never_tears_down_station(self):
        status = {"interface": "wlan0", "hotspot_supported": True}
        private_text = "iw phy phy7 info: private diagnostic"
        failures = (
            (subprocess.TimeoutExpired(private_text, 3), "超时"),
            (subprocess.CalledProcessError(1, private_text, stderr=private_text), "无法读取"),
            (FileNotFoundError(private_text), "无法读取"),
            ("Wiphy phy7\n", "没有确认可用"),
            (BOARD_PHY.replace("5180 MHz [36] (20.0 dBm)", "5180 MHz [36] (no IR)"), "没有确认可用"),
        )
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "PROFILES", Path(work)), patch.object(settings, "NET_DEVICES", Path(work)), \
                patch.object(settings, "HOTSPOT_RADIO_PROFILE", Path(work) / "radio.json"):
            settings.HOTSPOT_RADIO_PROFILE.write_text('{"security":"sae","band":"a","channel":44}')
            for result, reason in failures:
                if isinstance(result, str):
                    result = subprocess.CompletedProcess([], 0, result, "")
                with self.subTest(reason=reason), patch.object(settings.subprocess, "run", side_effect=[
                        board_iw(["iw", "dev", "wlan0", "info"]), result]), \
                        patch.object(settings, "nmcli") as nmcli, patch.object(settings, "write_profile") as write:
                    with self.assertRaisesRegex(RuntimeError, f"5 GHz 信道 44.*{reason}") as error:
                        settings.hotspot_start(status, {})
                    self.assertNotIn(private_text, str(error.exception))
                    nmcli.assert_not_called()
                    write.assert_not_called()
            with patch.object(settings.subprocess, "run", return_value=subprocess.CompletedProcess(
                    [], 0, "Interface wlan0\n", "")) as iw:
                with self.assertRaisesRegex(RuntimeError, "无法识别当前无线接口的 PHY"):
                    settings.hotspot_start(status, {})
                self.assertEqual(iw.call_count, 1)

    def test_inactive_hotspot_save_defers_channel_selection_without_a_radio(self):
        status = {"interface": None, "hotspot_active": False, "hotspot_has_saved_password": False,
                  "hotspot_ssid": "Studio"}
        with tempfile.TemporaryDirectory() as work, \
                patch.object(settings, "PROFILES", Path(work)), patch.object(settings, "WIFI_LOCK", Path(work) / "lock"), \
                patch.object(settings, "HOTSPOT_RADIO_PROFILE", Path(work) / "radio.json"), \
                patch.object(settings, "wifi_status", return_value=status), \
                patch.object(settings, "nmcli") as nmcli, patch.object(settings.subprocess, "run") as run:
            settings.wifi_action("hotspot-save", {"band": "5", "password": "new-password"})
            path = settings.profile_path(settings.HOTSPOT_UUID)
            self.assertIn("autoconnect=false", path.read_text())
            self.assertIn("band=a\n", path.read_text())
            self.assertNotIn("channel=", path.read_text())
            nmcli.assert_called_once_with("connection", "load", str(path))
            run.assert_not_called()

    def test_rollback_does_not_restart_an_ineligible_original_hotspot_channel(self):
        with tempfile.TemporaryDirectory() as work, patch.object(settings, "NET_DEVICES", Path(work)), \
                patch.object(settings, "PROFILES", Path(work)), \
                patch.object(settings.subprocess, "run", side_effect=board_iw), \
                patch.object(settings, "nmcli") as nmcli:
            settings.profile_path(settings.HOTSPOT_UUID).write_text("[wifi]\nband=a\nchannel=44\n")
            with self.assertRaisesRegex(RuntimeError, "5 GHz 信道 44：该信道当前不可用于热点"):
                settings.restore_hotspot("wlan0")
            nmcli.assert_not_called()

    def test_new_hotspot_starts_requery_driver_and_keep_saved_sae_credentials(self):
        status = {"interface": "wlan0", "hotspot_active": False, "hotspot_supported": True,
                  "hotspot_has_saved_password": True, "hotspot_ssid": "Studio", "wifi_devices": ["wlan0"]}
        active = {**status, "hotspot_active": True, "hotspot_interface": "wlan0", "wifi_enabled": False}
        with tempfile.TemporaryDirectory() as work, ExitStack() as stack:
            root = Path(work)
            for name, value in (("PROFILES", root), ("NET_DEVICES", root), ("WIFI_INTENT", root / "intent"),
                                ("HOTSPOT_RADIO_PROFILE", root / "radio.json")):
                stack.enter_context(patch.object(settings, name, value))
            settings.HOTSPOT_RADIO_PROFILE.write_text('{"security":"sae","band":"a","channel":44}')
            settings.profile_path(settings.HOTSPOT_UUID).write_bytes(
                settings.keyfile(settings.HOTSPOT_UUID, "Studio", "sae", "saved-password", True, ap_channel=("a", 44)))
            phy = board_iw(["iw", "phy", "phy7", "info"])
            changed = subprocess.CompletedProcess(phy.args, 0, phy.stdout.replace("5180 MHz [36]", "5745 MHz [149]"), "")
            dev = board_iw(["iw", "dev", "wlan0", "info"])
            iw = stack.enter_context(patch.object(settings.subprocess, "run",
                                                   side_effect=[dev, phy] * 2 + [dev, changed] * 2))
            for name, value in (("wifi_status", active), ("publish_hotspot", active), ("active_connections", {}),
                                ("pause_wifi_for_hotspot", None), ("radio_on", None), ("wait_for_device", None),
                                ("configure_hotspot_dns", False), ("hotspot_password", "saved-password"),
                                ("nmcli", "yes")):
                stack.enter_context(patch.object(settings, name, return_value=value))
            activate = stack.enter_context(patch.object(settings, "activate_profile"))
            for channel in (36, 149):
                settings.hotspot_start(status, {"band": "5"})
                profile = activate.call_args.args[2]
                self.assertIn(f"band=a\nchannel={channel}\n".encode(), profile)
                self.assertIn(b"key-mgmt=sae\n", profile)
                self.assertIn(b"pmf=3\npsk=saved-password\n", profile)
            self.assertEqual([call.args[0] for call in iw.call_args_list], [dev.args, phy.args] * 4)

    def test_driver_rejection_reports_selected_channel_and_rolls_back_without_leaking_secrets(self):
        status = {"interface": "wlan0", "wifi_devices": ["wlan0"], "hotspot_active": False,
                  "hotspot_supported": True, "radio_enabled": True, "hotspot_ssid": "Studio"}
        active = {"wlan0": "station"}
        autoconnect = "yes"
        secret = "private-passphrase"
        loses_eligibility = False
        ap_attempts = []
        def iw(args, **kwargs):
            result = board_iw(args, **kwargs)
            if loses_eligibility and not active:
                result.stdout = result.stdout.replace("5180 MHz [36] (20.0 dBm)", "5180 MHz [36] (no IR)")
            return result

        def cli(*args, wait=5):
            nonlocal autoconnect
            if args[:2] == ("-g", "GENERAL.AUTOCONNECT"):
                return autoconnect
            if args[:2] == ("device", "set"):
                autoconnect = args[-1]
            if args[:2] == ("device", "disconnect"):
                active.clear()
            if args[:3] == ("connection", "up", "uuid"):
                if args[3] == settings.HOTSPOT_UUID:
                    self.assertEqual(wait, 25)
                    ap_attempts.append(args)
                    raise RuntimeError(f"nmcli connection up: driver rejected channel; psk={secret}")
                self.assertEqual(wait, 14)
                active[args[-1]] = args[3]
            return ""
        with tempfile.TemporaryDirectory() as work, ExitStack() as stack:
            root = Path(work)
            for name, value in (("PROFILES", root), ("NET_DEVICES", root), ("WIFI_INTENT", root / "intent"),
                                ("HOTSPOT_RADIO_PROFILE", root / "radio.json"), ("HOTSPOT_DNS_CONF", root / "dns")):
                stack.enter_context(patch.object(settings, name, value))
            settings.HOTSPOT_RADIO_PROFILE.write_text('{"security":"sae","band":"a","channel":44}')
            settings.HOTSPOT_DNS_CONF.write_bytes(b"original DNS")
            settings.WIFI_INTENT.write_bytes(b"on")
            path = settings.profile_path(settings.HOTSPOT_UUID)
            previous = settings.keyfile(settings.HOTSPOT_UUID, "Original", "sae", "old-password", True,
                                        ap_channel=("a", 44))
            path.write_bytes(previous)
            stack.enter_context(patch.object(settings.subprocess, "run", side_effect=iw))
            stack.enter_context(patch.object(settings.time, "sleep"))
            stack.enter_context(patch.object(settings, "active_connections", side_effect=lambda: dict(active)))
            stack.enter_context(patch.object(settings, "nmcli", side_effect=cli))
            stack.enter_context(patch.object(settings, "radio_on"))
            stack.enter_context(patch.object(settings, "wait_for_device"))
            for loses_eligibility, reason in ((False, "无线驱动拒绝"), (True, "当前无线网卡在该频段没有确认可用")):
                with self.subTest(reason=reason):
                    reported_channel = 44 if loses_eligibility else 36
                    with self.assertRaisesRegex(RuntimeError, f"5 GHz 信道 {reported_channel}：{reason}") as error:
                        settings.hotspot_start(status, {"password": secret})
                    self.assertNotIn(secret, str(error.exception))
                    self.assertNotIn("nmcli", str(error.exception))
                    self.assertEqual(path.read_bytes(), previous)
                    self.assertEqual(settings.HOTSPOT_DNS_CONF.read_bytes(), b"original DNS")
                    self.assertEqual(settings.WIFI_INTENT.read_bytes(), b"on")
                    self.assertEqual(active, {"wlan0": "station"})
                    self.assertEqual(autoconnect, "yes")
            self.assertEqual(len(ap_attempts), 1)

    def test_station_restore_after_ap_started_but_intent_write_failed(self):
        status = {"interface": "wlan0", "wifi_devices": ["wlan0", "wlan1"], "hotspot_active": False,
                  "hotspot_supported": True, "wifi_enabled": True, "radio_enabled": True}
        active = {"wlan0": "router0", "wlan1": "router1"}
        auto = {"wlan0": "yes", "wlan1": "no"}
        def cli(*args, **_):
            if args[:2] == ("-g", "GENERAL.AUTOCONNECT"): return auto[args[-1]]
            if args[:2] == ("device", "set"): auto[args[2]]=args[-1]
            if args[:2] == ("device", "disconnect"): active.pop(args[2], None)
            if args[:3] == ("connection", "down", "uuid"): active.pop("wlan0", None)
            if args[:3] == ("connection", "up", "uuid"): active[args[-1]]=args[3]
            return ""
        with tempfile.TemporaryDirectory() as work, ExitStack() as st:
            root = Path(work)
            for key, val in (("PROFILES",root), ("HOTSPOT_DNS_CONF",root/"dns"), ("WIFI_INTENT",root/"intent"),
                             ("NET_DEVICES", root), ("HOTSPOT_RADIO_PROFILE", root / "radio.json")):
                st.enter_context(patch.object(settings, key, val))
            st.enter_context(patch.object(settings.subprocess, "run", side_effect=board_iw))
            real_write = settings.write_profile
            def write(path, data):
                if path == settings.WIFI_INTENT and data == b"off":
                    raise OSError("intent write fixture failure")
                real_write(path, data)
            settings.WIFI_INTENT.write_bytes(b"on")
            settings.HOTSPOT_DNS_CONF.write_bytes(b"old dns")
            def activate(uuid, dev, data):
                settings.profile_path(uuid).write_bytes(data)
                active[dev] = uuid
            for name, replacement in (("nmcli",cli), ("active_connections",lambda:dict(active)),
                    ("activate_profile",activate), ("write_profile",write), ("hotspot_keyfile",lambda *_:b"ap"),
                    ("radio_on",lambda:None), ("wait_for_device",lambda *_:None)):
                st.enter_context(patch.object(settings,name,replacement))
            st.enter_context(patch.object(settings.time,"sleep"))
            with self.assertRaisesRegex(OSError,"intent write"):
                settings.hotspot_start(status,{})
            self.assertEqual(active,{"wlan0":"router0","wlan1":"router1"})
            self.assertEqual(auto,{"wlan0":"yes","wlan1":"no"})
            self.assertEqual(settings.HOTSPOT_DNS_CONF.read_bytes(), b"old dns")
            self.assertEqual(settings.WIFI_INTENT.read_bytes(), b"on")
            self.assertFalse(settings.profile_path(settings.HOTSPOT_UUID).exists())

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


    def test_driver_feedback_only_explicit_failure_on_selected_interface(self):
        for record in ("wlan1: Failed to start AP functionality",
                       "p2p-dev-wlan0: Failed to start AP functionality",
                       "wlan0: AP-DISABLED", "wlan0: CTRL-EVENT-DISCONNECTED",
                       "wlan0: NetworkManager has secrets required",
                       "wlan0: CTRL-EVENT-SSID-TEMP-DISABLED"):
            self.assertIsNone(settings._driver_error_for_line("wlan0", record))
        self.assertEqual(settings._driver_error_for_line("wlan0",
            "wlan0: Failed to start AP functionality extra SSID password=private"),
            "无线驱动拒绝启动热点")

    def test_driver_error_event_is_immediate_scoped_and_sanitized(self):
        import io
        import json
        import threading
        from contextlib import redirect_stderr
        from unittest.mock import MagicMock
        seen = threading.Event()
        class Sink(io.StringIO):
            def flush(self):
                seen.set()
                return super().flush()
        sink = Sink()
        proc = MagicMock()
        proc.stdout = io.StringIO("other: Failed to start AP functionality\n"
                                  "wlan0: Failed to start AP functionality secret_password\n")
        proc.poll.return_value = None
        with redirect_stderr(sink), patch.object(settings.subprocess, "Popen", return_value=proc) as spawn, \
                patch.object(settings.time, "time_ns", return_value=1234567890123456789):
            with settings.hotspot_driver_feedback("wlan0") as reported:
                self.assertTrue(seen.wait(1))
                self.assertEqual(reported, ["无线驱动拒绝启动热点"])
                self.assertEqual(json.loads(sink.getvalue()), {"event": "hotspot-driver-error",
                                 "error": "无线驱动拒绝启动热点"})
        argv = spawn.call_args.args[0]
        self.assertEqual(argv[argv.index("--since") + 1], "@1234567890.123456")
        self.assertIn("wpa_supplicant.service", argv)
        proc.terminate.assert_called_once()
        self.assertNotIn("secret_password", sink.getvalue())

    def test_fallback_in_same_band_outside_preferred_three_channels(self):
        info = "Supported interface modes:\n\t * AP\n\tBand 1:\n\t\tFrequencies:\n\t\t\t* 2422 MHz [3] (20.0 dBm)\n"
        with patch.object(settings, "read", return_value="phy7"), patch.object(settings, "iw_info", return_value=info):
            self.assertEqual(settings.select_hotspot_channel("wlan0", ("bg", 6)), ("bg", 3))
            with self.assertRaisesRegex(RuntimeError, "没有确认可用"):
                settings.select_hotspot_channel("wlan0", ("a", 44))

    def test_optional_journal_failure_preserves_normal_activation_path(self):
        with patch.object(settings.subprocess, "Popen", side_effect=FileNotFoundError):
            with settings.hotspot_driver_feedback("wlan0") as reported:
                self.assertEqual(reported, [])

if __name__ == "__main__":
    unittest.main()
