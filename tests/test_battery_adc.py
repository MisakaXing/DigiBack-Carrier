import json
import hashlib
import importlib.util
import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "modules" / "appliance"))
import battery_adc as adc


class BatteryTelemetryTest(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.profile = Path(directory.name) / "calibration.json"
        self.chip = self.profile.with_name("fixture-chip-id")
        self.chip.write_text("123456789ABCDEFFEDCBA01234567890\n")
        replacement = patch.object(adc, "CHIP_ID", self.chip)
        replacement.start()
        self.addCleanup(replacement.stop)
        self.soc = self.profile.with_name("soc.json")
        self.adc_state = self.profile.with_name("adc.json")
        self.old_profile = self.profile.with_name("old-cal.json")
        self.old_charge = self.profile.with_name("old-charge.json")
        for key,value in (("VOLTAGE_CALIBRATION",self.old_profile),("CHARGE_PROFILE",self.old_charge)):
            replacement=patch.object(adc,key,value)
            replacement.start()
            self.addCleanup(replacement.stop)
        replacement = patch.object(adc, "DEVICE_POWER_CONFIG", self.profile)
        replacement.start()
        self.addCleanup(replacement.stop)
        replacement = patch.object(adc, "SOC_STATE", self.soc)
        replacement.start()
        self.addCleanup(replacement.stop)
        replacement = patch.object(adc, "ADC_STATE", self.adc_state)
        replacement.start()
        self.addCleanup(replacement.stop)

    def test_disconnect_overrides_last_charge_phase(self):
        for connected, phase, complete, charging in [
                (True, 3, False, True), (True, 7, False, False),
                (False, 7, False, False), (True, 0, False, False)]:
            with self.subTest(connected=connected, phase=phase), \
                    patch.object(adc, "read", return_value=8), \
                    patch.object(adc, "transfer", return_value=bytes([int(connected), phase << 5])), \
                    patch.object(adc, "protocol", return_value="USB PD") as protocol, \
                    patch.object(adc, "maintain_charger_configuration") as maintain, \
                    patch.object(adc, "battery_measurements", return_value={"millivolts": 11772, "estimate": 71}):
                state = adc.sample()
                self.assertEqual((state["connected"], state["complete"], state["charging"]),
                                 (connected, complete, charging))
                self.assertEqual(protocol.called, connected)
                self.assertEqual(maintain.called, connected)
                self.assertEqual(state["estimate"], 71)

    def test_full_requires_phase_and_consistent_measurements(self):
        ok = dict(connected=True, charge_target_millivolts=12700, adc_millivolts=12683,
                  millivolts=12683, battery_milliamps=0)
        with patch.object(adc, "read", return_value=1270):
            self.assertTrue(adc.confirmed_full(ok, 7))
            self.assertFalse(adc.confirmed_full(ok, 3))
            for bad in (dict(connected=False), dict(millivolts=11147, adc_millivolts=11147),
                        dict(millivolts=None), dict(battery_milliamps=None),
                        dict(charge_target_millivolts=None), dict(adc_millivolts=11147),
                        dict(battery_milliamps=500), dict(battery_milliamps=-250)):
                with self.subTest(bad=bad):
                    self.assertFalse(adc.confirmed_full(dict(ok, **bad), 7))
        with patch.object(adc, "read", return_value=1200):
            self.assertFalse(adc.confirmed_full(ok, 7))
        with patch.object(adc, "read", side_effect=OSError()):
            self.assertFalse(adc.confirmed_full(ok, 7))

    def test_stale_persisted_full_is_unknown_at_low_pack_voltage(self):
        self.soc.write_text(json.dumps(dict(percent=100, time=50, connected=True, current=0)))
        with patch.object(adc, "check_chip"), patch.object(adc, "protocol"), \
                patch.object(adc, "read_charger", return_value=bytes([7, 3 << 5])), \
                patch.object(adc, "maintain_charger_configuration", return_value=12700), \
                patch.object(adc, "battery_measurements", return_value=dict(adc_millivolts=11147,
                             millivolts=11147, estimate=28, battery_milliamps=0)), \
                patch.object(adc.time, "monotonic", return_value=55):
            sample = adc.sample()
            self.assertTrue(sample["soc_unreliable"])
            self.assertFalse(sample["complete"])
            self.assertNotIn("soc_estimate", sample)
            self.assertEqual(json.loads(self.soc.read_text())["percent"], 100)

    def test_contradicted_full_survives_adc_dropouts_and_plug_transition(self):
        self.soc.write_text(json.dumps(dict(percent=100, time=50, connected=True, current=0)))
        good = dict(connected=True, charge_target_millivolts=12700, complete=True,
                    millivolts=12650, adc_millivolts=12650, estimate=100, battery_milliamps=0)
        cases = [
            (good, False),
            (dict(good, complete=False, millivolts=12200, adc_millivolts=12200), False),
            (dict(good, connected=False, complete=False, millivolts=11147, adc_millivolts=11147), True),
            (dict(connected=False, complete=False), True),
            (dict(good, complete=False, millivolts=12500, adc_millivolts=12500), True),
            (good, False),
        ]
        for i, (reading, unreliable) in enumerate(cases):
            with self.subTest(i=i):
                candidate = dict(reading)
                self.assertEqual(adc.estimate_soc(candidate, now=52+i*2), 99 if unreliable else 100)
                self.assertEqual(candidate.get("soc_unreliable", False), unreliable)

    def test_old_full_reanchors_with_stable_charging_even_after_missed_poll(self):
        self.soc.write_text(json.dumps(dict(percent=100, time=50, connected=True,
                                            current=1090, soc_unreliable=True)))
        def take(now, raw, connected=True):
            data = dict(connected=connected, complete=False, charge_target_millivolts=12700)
            if raw is not None:
                data.update(adc_millivolts=raw, millivolts=raw-42,
                            estimate=adc.estimate(raw-42), battery_milliamps=1090 if connected else -400)
            return adc.estimate_soc(data, now=now), data
        for now, raw in ((52,11880),(54,11600),(56,11881),(58,None),(60,11884)):
            with self.subTest(now=now):
                self.assertTrue(take(now,raw)[1]["soc_unreliable"])
        value, reading = take(62,11879)
        self.assertEqual(value, adc.estimate(11879-42))
        self.assertNotIn("soc_unreliable", reading)
        self.assertTrue(reading["soc_voltage_estimated"])
        self.assertEqual(json.loads(self.soc.read_text())["percent"], float(value))
        self.assertEqual(take(64,11876,False)[0], value)
        self.assertLess(take(66,11881)[0], 95)
        # A host reboot invalidates old monotonic history; fresh voltage seeds at a plausible estimate.
        self.assertTrue(take(1,11883)[1]["soc_voltage_estimated"])
        self.assertLess(take(3,11879)[0], 95)

    def test_active_protocol_ignores_capability_bits(self):
        for bits, name in [(0x88, "USB PD"), (0x18, "USB PD EPR"), (4, "QC 3.0"),
                           (2, "QC 2.0"), (1, "BC 1.2"), (0x60, "无快充协议")]:
            with self.subTest(bits=bits), patch.object(adc, "transfer", return_value=bytes([bits])):
                self.assertEqual(adc.protocol(), name)

    def test_input_power_without_net_charge_uses_external_supply_state(self):
        for phase, current, charge_mw, discharge_mw, label, external in [
                (3, 0, 0, 0, "电池没有在充电", True),
                (3, -120, 0, 1440, "电池没有在充电", True),
                (3, 415, 4980, 0, "恒流充电", False),
                (7, 0, 0, 0, "芯片报告充电结束 · 满电未确认", True)]:
            registers = {0x14: 0x20, 0x2f: 0, 0x2e: 0x80, 0x3b: 12000, 0x33: current}
            with self.subTest(phase=phase, current=current), \
                    patch.object(adc, "check_chip"), \
                    patch.object(adc, "transfer", return_value=bytes([1, phase << 5])), \
                    patch.object(adc, "protocol", return_value="无快充协议"), \
                    patch.object(adc, "maintain_charger_configuration"), \
                    patch.object(adc, "read", side_effect=lambda reg, *args, **kwargs: registers[reg]):
                result = adc.sample()
                self.assertEqual((result["status"], result["external_power_only"]), (label, external))
                self.assertEqual(result["charging"], current > 0)
                self.assertEqual(result["battery_milliamps"], current)
                self.assertEqual(result["charge_milliwatts"], charge_mw)
                self.assertEqual(result["discharge_milliwatts"], discharge_mw)
                self.assertNotIn("raw_discharge_milliwatts", result)

    def test_reports_measured_signed_battery_current(self):
        for input_present, ibat_enabled, current in [(True, False, 542), (False, True, -256), (False, False, 0)]:
            registers = {0x2e: 0x80, 0x3b: 11772, 0x14: 0x20 if ibat_enabled else 0, 0x2f: 0, 0x33: current}
            with self.subTest(input_present=input_present, ibat_enabled=ibat_enabled), \
                    patch.object(adc, "transfer"), \
                    patch.object(adc, "read", side_effect=lambda reg, *args, **kwargs: registers[reg]) as read:
                state = adc.battery_measurements(input_present)
                self.assertEqual(state.get("battery_milliamps"), current if input_present or ibat_enabled else None)
                self.assertEqual(state.get("charge_milliamps"), current if input_present else None)
                self.assertEqual(state.get("charge_milliwatts"), 6380 if input_present else None)
                self.assertEqual(state.get("discharge_milliwatts"), 3014 if ibat_enabled else 0 if input_present else None)
                if input_present or ibat_enabled:
                    read.assert_any_call(0x33, 2, signed=True)

    def test_unplugged_ibat_only_reports_power_from_discharge_cluster(self):
        for current, discharge_mw in [
                (-500, 6000), (-150, 1800), (-149, None), (-57, None), (0, None), (30, None)]:
            registers = {0x14: 0x20, 0x2f: 0, 0x2e: 0x80, 0x3b: 12000, 0x33: current}
            with self.subTest(current=current), \
                    patch.object(adc, "read", side_effect=lambda reg, *args, **kwargs: registers[reg]):
                result = adc.battery_measurements(False)
                self.assertEqual(result["millivolts"], 12000)
                self.assertNotIn("charge_milliamps", result)
                self.assertNotIn("charge_milliwatts", result)
                if discharge_mw is None:
                    self.assertEqual(result["adc_milliamps"], current)
                    self.assertNotIn("battery_milliamps", result)
                    self.assertNotIn("discharge_milliwatts", result)
                    self.assertNotIn("raw_discharge_milliwatts", result)
                else:
                    self.assertEqual(result["battery_milliamps"], current)
                    self.assertEqual(result["discharge_milliwatts"], discharge_mw)
                    self.assertEqual(result["raw_discharge_milliwatts"], discharge_mw)

    def test_battery_polls_clear_averaging_and_restore_only_the_saved_bits(self):
        for preference in (0, 4, 8, 12):
            self.adc_state.unlink(missing_ok=True)
            registers = {0x1b: 0x80, 0x2e: 0xa0 | preference, 0x14: 0x20,
                         0x2f: 0, 0x3b: 12000, 0x33: -500}
            writes = []

            def read(reg, *args, **kwargs):
                if reg == 0x2e and registers[reg] & 0xc0 == 0xc0:
                    registers[reg] &= ~0x80  # One-shot conversion completes.
                if reg == 0x33 and not registers[0x1b] & 0x07:
                    self.assertEqual(registers[0x2e], 0x80)
                return registers[reg]

            def write(address, register, value):
                self.assertEqual((address, register), ("w2@0x6b", "0x2e"))
                writes.append(int(value, 16))
                registers[0x2e] = writes[-1]

            with self.subTest(preference=preference), patch.object(adc, "check_chip"), \
                    patch.object(adc, "read_charger", side_effect=lambda *args: bytes([registers[0x1b], 0])), \
                    patch.object(adc, "read", side_effect=read), \
                    patch.object(adc, "transfer", side_effect=write), patch.object(adc.time, "sleep"), \
                    patch.object(adc, "protocol"), patch.object(adc, "maintain_charger_configuration"):
                self.assertEqual(adc.sample()["discharge_milliwatts"], 6000)
                self.assertEqual(writes, [0x80 | preference] + ([0x80, 0, 0xc0, 0x80] if preference else []))
                writes.clear()
                self.assertEqual(adc.sample()["discharge_milliwatts"], 6000)
                self.assertEqual(writes, [])

                registers[0x2e] = 0xac  # Averaging bits reappear after a charger reset.
                self.assertEqual(adc.sample(startup=True)["discharge_milliwatts"], 6000)
                self.assertEqual(writes, [0x8c, 0x80, 0, 0xc0, 0x80])

                writes.clear()
                registers.update({0x1b: 0x84, 0x2e: 0x90, 0x33: 0})
                self.assertEqual(adc.sample()["discharge_milliwatts"], 0)
                self.assertEqual(writes, [0x80] + ([0x88] if preference & adc.ADC_AVG else []))
                self.assertEqual(registers[0x2e], 0x80 | (preference & adc.ADC_AVG))

    def test_averaging_clear_must_read_back_before_ibat_is_used(self):
        registers = {0x2e: 0x88, 0x14: 0x20, 0x2f: 0, 0x3b: 12000}
        with patch.object(adc, "read", side_effect=lambda reg, *args: registers[reg]) as read, \
                patch.object(adc, "transfer") as transfer:
            result = adc.battery_measurements(False)
        transfer.assert_called_once_with("w2@0x6b", "0x2e", "0x80")
        self.assertNotIn(0x33, [call.args[0] for call in read.call_args_list])
        self.assertEqual(result["adc_millivolts"], 12000)
        self.assertNotIn("discharge_milliwatts", result)

    def test_unwritable_adc_state_preserves_charger_preference(self):
        self.adc_state.mkdir()
        registers = {0x2e: 0x80, 0x14: 0x20, 0x2f: 0, 0x3b: 12000, 0x33: -500}
        with patch.object(adc, "read", side_effect=lambda reg, *args, **kwargs: registers[reg]), \
                patch.object(adc, "transfer") as transfer:
            self.assertEqual(adc.battery_measurements(False)["discharge_milliwatts"], 6000)
            registers[0x2e] = 0x88
            result = adc.battery_measurements(False)
        transfer.assert_not_called()
        self.assertEqual(result["adc_millivolts"], 12000)
        self.assertNotIn("discharge_milliwatts", result)

    def test_discharge_ema_uses_elapsed_time_without_filtering_soc_current(self):
        registers = {0x2e: 0x80, 0x14: 0x20, 0x2f: 0, 0x3b: 12000}
        with patch.object(adc, "check_chip"), patch.object(adc, "read_charger") as status, \
                patch.object(adc, "protocol"), patch.object(adc, "maintain_charger_configuration"), \
                patch.object(adc, "read", side_effect=lambda reg, *args, **kwargs: registers[reg]), \
                patch.object(adc.time, "monotonic") as clock:
            for now, input_bits, current, expected in [
                    (100, 0, -500, 6000),
                    (104, 0, -600, 6472),  # Exactly +20% is smoothed.
                    (108, 0, -600, 6759),  # Eight seconds total, one time constant.
                    (109, 0, -750, 9000),  # Larger changes pass straight through.
                    (125, 0, -800, 9600),  # A long gap starts a new filter.
                    (126, 2, 0, 0),
                    (127, 0, -820, 9840),  # The plug resets the filter.
            ]:
                with self.subTest(now=now):
                    clock.return_value = now
                    status.return_value = bytes([input_bits, 0])
                    registers[0x33] = current
                    result = adc.sample()
                    self.assertEqual(result["discharge_milliwatts"], expected)
                    self.assertEqual(result["battery_milliamps"], current)
                    self.assertEqual(json.loads(self.soc.read_text())["current"], current)
                    if not input_bits:
                        self.assertEqual(result["raw_discharge_milliwatts"], -12 * current)

    def test_restores_measurement_after_charger_reset(self):
        registers = {0x14: 0x16, 0x2f: 0xD0, 0x2e: 0x80, 0x3b: 12100, 0x33: -370}

        def write(address, register, value):
            self.assertEqual(address, "w2@0x6b")
            registers[int(register, 16)] = int(value, 16)

        with patch.object(adc, "read", side_effect=lambda reg, *args, **kwargs: registers[reg]), \
                patch.object(adc, "transfer", side_effect=write):
            self.assertEqual(adc.battery_measurements(False)["discharge_milliwatts"], 4477)
            self.assertEqual(registers[0x14], 0x36)
            self.assertEqual(registers[0x2f], 0x80)

    def test_charger_register_read_retries_nack(self):
        nack = subprocess.CalledProcessError(1, 'i2ctransfer')
        with patch.object(adc, 'transfer', side_effect=[nack, nack, b'\x08']) as transfer, \
                patch.object(adc.time, 'sleep'):
            self.assertEqual(adc.read(0x48), 8)
            self.assertEqual(transfer.call_count, 3)

    def test_adc_dropout_keeps_soc_but_does_not_expose_a_voltage_for_shutdown(self):
        self.assertEqual(adc.estimate_soc({"connected": False, "complete": False, "estimate": 67}, now=10), 67)
        with patch.object(adc, "check_chip"), \
                patch.object(adc, "read_charger", return_value=bytes([6, 3 << 5])), \
                patch.object(adc, "protocol", return_value="无快充协议"), \
                patch.object(adc, "maintain_charger_configuration", return_value=12700), \
                patch.object(adc, "battery_measurements", side_effect=RuntimeError("ADC 转换超时")):
            result = adc.sample()
        self.assertTrue(result["connected"])
        self.assertFalse(result["calibration_allowed"])
        self.assertNotIn("estimate", result)
        self.assertNotIn("millivolts", result)
        self.assertEqual(result["soc_estimate"], 67)
        self.assertEqual(result["battery_adc_error"], "ADC 转换超时")

    def test_soc_integrates_signed_current_without_plug_or_unplug_jump(self):
        battery = {"connected": False, "complete": False, "estimate": 62, "battery_milliamps": -600}
        charge = dict(battery, connected=True, estimate=89, battery_milliamps=600)
        self.assertEqual(adc.estimate_soc(battery, now=0), 62)
        self.assertEqual(adc.estimate_soc(charge, now=2), 62)
        for second in range(4, 146, 2):
            percent = adc.estimate_soc(charge, now=second)
        self.assertEqual(percent, 63)
        # A weak adapter can supply some system power while the battery still discharges.
        supplement = dict(charge, battery_milliamps=-600)
        for second in range(146, 292, 2):
            percent = adc.estimate_soc(supplement, now=second)
        self.assertEqual(percent, 62)
        self.assertEqual(adc.estimate_soc(dict(battery, estimate=48), now=292), 62)

    def test_soc_skips_unknown_time_and_recovers_from_bad_state(self):
        battery = {"connected": False, "complete": False, "estimate": 70, "battery_milliamps": -2000}
        self.soc.write_text('{"percent":NaN,"time":0}')
        self.assertEqual(adc.estimate_soc(battery, now=1), 70)
        self.assertEqual(adc.estimate_soc(dict(battery, estimate=40), now=3601), 70)
        self.assertEqual(json.loads(self.soc.read_text())["percent"], 70)

    def test_short_adc_dropout_uses_the_valid_measurements_on_both_sides(self):
        charge = {"connected": True, "complete": False, "estimate": 62, "battery_milliamps": 600}
        adc.estimate_soc(charge, now=10)
        missed = {"connected": True, "complete": False}
        self.assertEqual(adc.estimate_soc(missed, now=12), 62)
        self.assertEqual(adc.estimate_soc(missed, now=14), 62)
        adc.estimate_soc(charge, now=16)
        self.assertAlmostEqual(json.loads(self.soc.read_text())["percent"], 62 + 600 * 6 / 86400)
        adc.estimate_soc(missed, now=18)
        adc.estimate_soc(charge, now=40)
        self.assertAlmostEqual(json.loads(self.soc.read_text())["percent"], 62 + 600 * 6 / 86400)

    def test_charge_done_needs_stable_near_target_voltage_to_anchor_soc(self):
        charged = {"connected": True, "complete": True, "estimate": 95, "millivolts": 11900,
                   "charge_target_millivolts": 12700, "battery_milliamps": 0}
        self.assertEqual(adc.estimate_soc(charged, now=1), 95)
        for second in range(3, 50, 2):
            percent = adc.estimate_soc(charged, now=second)
        self.assertEqual(percent, 95)
        full = dict(charged, millivolts=12500, estimate=100)
        self.assertEqual(adc.estimate_soc(full, now=51), 95)
        for second in range(53, 171, 2):
            percent = adc.estimate_soc(full, now=second)
        self.assertEqual(percent, 100)

    def test_calibration_uses_raw_high_resolution_reading_and_persists_once(self):
        adc.ensure_device_power_config()
        with patch.object(adc, "check_chip"), patch.object(adc, "read", return_value=0), \
                patch.object(adc, "battery_voltage", return_value=12558) as measure:
            result = adc.calibrate_voltage(12470)
        measure.assert_called_once_with(fresh=True)
        self.assertAlmostEqual(result["voltage_calibration_factor"], 0.9929925147316452)
        registers = {0x2e: 0x80, 0x14: 0x20, 0x2f: 0, 0x33: -500}
        with patch.object(adc, "read", side_effect=lambda reg, *args, **kwargs: registers[reg]), \
                patch.object(adc, "battery_voltage", return_value=12558):
            state = adc.battery_measurements(False)
        self.assertEqual((state["adc_millivolts"], state["millivolts"]), (12558, 12470))
        self.assertAlmostEqual(state["voltage_calibration_factor"], adc.load_voltage_calibration())

    def test_device_identity_matches_about_service(self):
        spec = importlib.util.spec_from_file_location("about_calibration_test",
            Path(adc.__file__).with_name("settings-service.py"))
        about = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(about)
        with patch.object(about, "CHIP_ID", self.chip):
            self.assertEqual(adc.calibration_identity()[0], about.device_serial())
            for invalid in ("", "GG", "0"*32, "f"*32, "0"*31 + "1"):
                self.chip.write_text(invalid)
                self.assertIsNone(adc.calibration_identity())
                self.assertIsNone(about.device_serial())

    def test_new_install_unbound_foreign_invalid_calibration_never_applied(self):
        self.assertEqual(adc.load_voltage_calibration(), 1.)
        self.assertFalse(self.profile.exists())
        legacy = {"reference_millivolts": 12100, "adc_millivolts": 12201}
        self.profile.write_text(json.dumps(legacy))
        self.assertEqual(adc.load_voltage_calibration(), 1.)
        serial, chip_hash = adc.calibration_identity()
        good = dict(measurement=legacy, schema=2, device_serial=serial, chip_id_sha256=chip_hash)
        for change in ({"device_serial":"ABCDEFGHIJ"}, {"chip_id_sha256":"f"*64},
                       {"schema":1},{"schema":2.0},{"measurement":dict(legacy,reference_millivolts=False)},
                       {"measurement":dict(legacy,adc_millivolts=8000)},{"measurement":None}):
            self.profile.write_text(json.dumps(dict(good, **change)))
            self.assertIsNone(adc.load_voltage_calibration_pair())
            self.assertEqual(adc.load_voltage_calibration(), 1.0)
        self.profile.write_text(json.dumps(good))
        self.assertEqual(adc.load_voltage_calibration_pair(), (12100, 12201))
        self.chip.unlink()
        self.assertEqual(adc.load_voltage_calibration(), 1.0)
        self.assertEqual(json.loads(self.profile.read_text()), good)

    def test_explicit_migration_preserves_exact_pair_and_rejects_rebinding(self):
        legacy = b'{"adc_millivolts": 12201,"reference_millivolts": 12100}\n'
        self.old_profile.write_bytes(legacy)
        digest = hashlib.sha256(legacy).hexdigest()
        serial, chip_hash = adc.calibration_identity()
        for args in [("BAD", chip_hash, digest), (serial, "0"*64, digest), (serial, chip_hash, "a"*64)]:
            with self.assertRaises(ValueError):
                adc.migrate_device_power(*args, "-")
            self.assertEqual(self.old_profile.read_bytes(), legacy)
        with patch.object(adc, "transfer", side_effect=AssertionError("migration must not access I2C")):
            result = adc.migrate_device_power(serial, chip_hash, digest, "-")["measurement"]
        self.assertEqual((result["reference_millivolts"], result["adc_millivolts"]), (12100, 12201))
        self.assertEqual(adc.load_voltage_calibration_pair(), (12100,12201))
        # Hazard on rollback: pre-binding readers use top-level pair keys without
        # checking identity. Do not publish such a pair in the persistent file.
        migrated = self.profile.read_bytes()
        self.assertNotIn("reference_millivolts", json.loads(migrated))
        self.assertNotIn("adc_millivolts", json.loads(migrated))
        with self.assertRaises(FileExistsError):
            adc.migrate_device_power(serial, chip_hash, digest, "-")
        self.assertEqual(self.profile.read_bytes(), migrated)

    def test_fresh_install_configure_creates_device_file_and_never_clobbers_it(self):
        def configured():
            with patch.object(adc, "check_chip"), patch.object(adc,"enable_discharge_measurement"), \
                    patch.object(adc,"maintain_charger_configuration",return_value=None), \
                    patch.object(adc,"_configure_adc_averaging",return_value=(0,False)), \
                    patch.object(adc,"read",return_value=0):
                adc.configure()
        configured()
        host=json.loads(self.profile.read_text())
        self.assertEqual(host["device_serial"],adc.calibration_identity()[0])
        self.assertEqual(host["measurement"],None)
        self.assertIsNone(adc.load_device_charge_profile())
        self.assertEqual(adc.load_voltage_calibration(),1)
        self.assertEqual(self.profile.stat().st_mode & 0o777,0o600)
        # Treat future/malformed configs as existing records; do not replace at boot.
        for raw in (b'{corrupt',json.dumps(dict(host,operator_note="preserve")).encode()):
            self.profile.write_bytes(raw)
            configured()
            self.assertEqual(self.profile.read_bytes(),raw)
        self.profile.unlink()
        self.old_charge.write_text("{}")
        configured()
        self.assertFalse(self.profile.exists())

    def test_unified_migrates_both_files_unchanged_and_preserves_charge_on_qt_recalibration(self):
        before = b'{"target_millivolts":12500,"pack_max_millivolts":12600}'
        old_m = b'{"reference_millivolts":12200,"adc_millivolts":12220}'
        self.old_charge.write_bytes(before); self.old_profile.write_bytes(old_m)
        sha=lambda b:hashlib.sha256(b).hexdigest()
        with self.assertRaises(ValueError):
            adc.migrate_device_power(*adc.calibration_identity(), sha(old_m), "-")
        self.assertFalse(self.profile.exists())
        adc.migrate_device_power(*adc.calibration_identity(),sha(old_m),sha(before))
        self.assertEqual(adc.load_device_charge_profile(),json.loads(before))
        self.assertEqual(self.old_charge.read_bytes(),before)
        self.assertEqual(self.old_profile.read_bytes(),old_m)
        original=self.profile.read_bytes()
        adc.ensure_device_power_config()
        self.assertEqual(self.profile.read_bytes(),original)
        with patch.object(adc, "check_chip"),patch.object(adc,"read",return_value=0), \
                patch.object(adc,"battery_voltage",return_value=12490):
            adc.calibrate_voltage(12410)
        self.assertEqual(adc.load_device_charge_profile(),json.loads(before))
        self.assertEqual(adc.load_voltage_calibration_pair(),(12410,12490))

    def test_factory_reset_regenerates_config_for_current_board_clears_legacy_and_soc_only(self):
        adc.ensure_device_power_config()
        cfg=json.loads(self.profile.read_text());cfg["measurement"]={"reference_millivolts":12100,"adc_millivolts":12200}
        cfg["charge_profile"]={"target_millivolts":12300,"pack_max_millivolts":12600}
        self.profile.write_text(json.dumps(cfg))
        self.old_charge.write_text("{}");self.old_profile.write_text("{}");self.soc.write_text("{}")
        photo=self.profile.with_name("photo.IIQ");photo.write_bytes(b"photo")
        baseline=self.profile.read_bytes()
        with patch.object(adc,"reset_safe_charge_profile",create=True,side_effect=RuntimeError("bad readback")):
            with self.assertRaises(RuntimeError):
                adc.reset_device_power_config()
        self.assertEqual(self.profile.read_bytes(),baseline)
        self.assertTrue(self.old_charge.exists() and self.old_profile.exists() and self.soc.exists())
        with patch.object(adc,"reset_safe_charge_profile",create=True,return_value=None) as reset:
            result=adc.reset_device_power_config()
            reset.assert_called_once_with(cfg["charge_profile"])
        self.assertIs(result["reset"],True)
        self.assertFalse(any(x.exists() for x in (self.old_charge,self.old_profile,self.soc)))
        self.assertEqual(adc.load_voltage_calibration(),1.)
        self.assertIsNone(adc.load_device_charge_profile())
        self.assertEqual(json.loads(self.profile.read_text()),adc._default_record(adc.calibration_identity()))
        self.assertEqual(photo.read_bytes(),b"photo")
        reset_bytes=self.profile.read_bytes()
        adc.ensure_device_power_config()
        self.assertEqual(self.profile.read_bytes(),reset_bytes)
        # Foreign or damaged unified data cannot be destructively reset on trust.
        self.profile.write_bytes(b'{corrupt')
        with self.assertRaises(ValueError):
            adc.reset_device_power_config()
        self.assertEqual(self.profile.read_bytes(),b'{corrupt')

    def test_reset_write_failure_preserves_originals_and_pending_reset_resumes(self):
        adc.ensure_device_power_config()
        old=self.profile.read_bytes()
        self.old_profile.write_text("cal");self.old_charge.write_text("charge");self.soc.write_text("soc")
        with patch.object(adc,"_write_record",side_effect=OSError("ENOSPC")):
            with self.assertRaises(OSError):
                adc.reset_device_power_config()
        self.assertEqual(self.profile.read_bytes(),old)
        self.assertEqual(self.old_profile.read_text(),"cal")
        self.assertEqual(self.old_charge.read_text(),"charge")
        self.assertEqual(self.soc.read_text(),"soc")
        # Simulate power loss after removing first legacy file but before the
        # remaining one can be unlinked. The confirmed flag must not be returned.
        real_unlink=Path.unlink
        def fail_one_unlink(path,*args,**kwargs):
            if path == self.old_charge:
                raise OSError("I/O failure")
            return real_unlink(path,*args,**kwargs)
        with patch.object(Path,"unlink",fail_one_unlink):
            with self.assertRaisesRegex(RuntimeError,"暂勿回滚"):
                adc.reset_device_power_config()
        self.assertTrue(json.loads(self.profile.read_text())["factory_reset_pending"])
        self.assertIsNone(adc.load_voltage_calibration_pair())
        self.assertEqual(self.old_charge.read_text(),"charge")
        adc.ensure_device_power_config()
        self.assertNotIn("factory_reset_pending",json.loads(self.profile.read_text()))
        self.assertFalse(any(x.exists() for x in (self.old_profile,self.old_charge,self.soc)))
        self.assertEqual(adc.load_voltage_calibration(),1.)

    def test_update_engines_exclude_local_calibration(self):
        base = Path(adc.__file__).resolve().parents[1] / "updater"
        for source in (base / "phaseone_update.py", base / "v2" / "engine.py"):
            spec = importlib.util.spec_from_file_location("test_engine", source)
            engine = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(engine)
            for path in ("/etc/phaseone/device-power.json","etc/phaseone/device-power.json",str(adc.DEVICE_POWER_CONFIG), "/etc/phaseone/battery-voltage-calibration.json",
                         "etc/phaseone/battery-voltage-calibration.json", "share/../../etc/phaseone/battery-voltage-calibration.json"):
                with self.assertRaises(engine.UpdateError):
                    engine.relative(path)

    def test_calibration_blocks_any_input_and_rechecks_before_save(self):
        adc.ensure_device_power_config()
        original = self.profile.read_bytes()
        with patch.object(adc, "check_chip"), patch.object(adc, "battery_voltage", return_value=12558) as measure:
            for connected in (1, 2, 4):
                with patch.object(adc, "read", return_value=connected):
                    with self.assertRaisesRegex(RuntimeError, "拔掉充电器"):
                        adc.calibrate_voltage(12490)
            measure.assert_not_called()
            with patch.object(adc, "read", side_effect=[0, 0, 1]):
                with self.assertRaisesRegex(RuntimeError, "拔掉充电器"):
                    adc.calibrate_voltage(12490)
            with patch.object(adc, "read", return_value=0):
                with self.assertRaisesRegex(ValueError, "5%"):
                    adc.calibrate_voltage(11000)
        self.assertEqual(self.profile.read_bytes(), original)
        self.assertEqual(set(self.profile.parent.iterdir()), {self.profile, self.chip})

    def test_fresh_voltage_converts_before_reading_and_restores_adc(self):
        with patch.object(adc, "read", side_effect=[0x88, 0x40, 12558]) as read, \
                patch.object(adc, "transfer") as transfer, patch.object(adc.time, "sleep"):
            self.assertEqual(adc.battery_voltage(fresh=True), 12558)
        self.assertEqual([call.args for call in transfer.call_args_list], [
            ("w2@0x6b", "0x2e", "0x8"), ("w2@0x6b", "0x2e", "0xc0"),
            ("w2@0x6b", "0x2e", "0x88")])
        self.assertEqual(read.call_args.args, (0x3b, 2))

    def test_startup_samples_a_fresh_battery_voltage(self):
        with patch.object(adc, "check_chip"), \
                patch.object(adc, "transfer", return_value=b"\x00\x00"), \
                patch.object(adc, "battery_measurements", return_value={"estimate": 1}) as measure:
            self.assertEqual(adc.sample(startup=True)["estimate"], 1)
            measure.assert_called_once_with(False, fresh=True)

    def test_startup_ibat_read_errors_keep_fresh_voltage(self):
        for ibat_response in ("0x00", "0x00 invalid", OSError("IBAT read failed"),
                              subprocess.TimeoutExpired("i2ctransfer", 2),
                              subprocess.CalledProcessError(1, "i2ctransfer")):
            with self.subTest(ibat_response=ibat_response), \
                    patch.object(adc, "check_chip"), \
                    patch.object(adc, "battery_voltage", return_value=9680) as voltage, \
                    patch.object(adc.time, "sleep"), \
                    patch.object(adc.subprocess, "check_output", side_effect=[
                        "0x00 0x00", "0x80", "0x20", "0x00", *([ibat_response] * 3),
                    ]) as command:
                self.adc_state.write_text('{"averaging":0,"discharge":[1,6000]}')
                previous = self.adc_state.read_bytes()
                result = adc.sample(startup=True)
                voltage.assert_called_once_with(fresh=True, control=0x80)
                self.assertEqual(command.call_args.args[0][-3:], ["w1@0x6b", "0x33", "r2"])
                self.assertEqual(result["adc_millivolts"], 9680)
                self.assertEqual(result["millivolts"], 9680)
                self.assertEqual(result["estimate"], 0)
                self.assertEqual(self.adc_state.read_bytes(), previous)
                for key in ("battery_adc_error", "adc_milliamps", "battery_milliamps",
                            "charge_milliamps", "charge_milliwatts", "discharge_milliwatts",
                            "raw_discharge_milliwatts"):
                    self.assertNotIn(key, result)

    def test_runtime_remeasures_zero_before_reporting_it(self):
        with patch.object(adc, "read", return_value=0), patch.object(adc, "transfer"), \
                patch.object(adc, "battery_voltage", side_effect=[9680, 9820]) as voltage:
            self.assertEqual(adc.battery_measurements(False)["estimate"], 1)
            self.assertTrue(voltage.call_args.kwargs["fresh"])

    def test_startup_sets_resolution_and_termination_without_resetting_charger(self):
        registers = {0x14: 0x16, 0x1b: 0x80, 0x2e: 0x3c, 0x09: 0x65, 0x10: 0x95, 0x0f: 0xa2}
        writes = []

        def write(address, register, value):
            self.assertEqual(address, "w2@0x6b")
            reg, data = int(register, 16), int(value, 16)
            writes.append((reg, data))
            registers[reg] = data & ~0x08 if reg == 0x10 else data

        with patch.object(adc, "check_chip"), patch.object(adc, "apply_charge_voltage", return_value=None), \
                patch.object(adc, "read", side_effect=registers.__getitem__), \
                patch.object(adc, "transfer", side_effect=write):
            self.assertEqual(adc.configure(), {
                "discharge_measurement": True, "adc_sample": 0,
                "termination_milliamps": 80, "termination_enabled": True,
            })
            self.assertEqual(writes, [(0x14, 0x36), (0x10, 0x9d), (0x09, 0x22), (0x2e, 0x0c), (0x2e, 0)])
            writes.clear()
            adc.maintain_charger_configuration()
            self.assertEqual(writes, [(0x10, 0x9d)])
            registers[0x09] = 0x05
            adc.maintain_charger_configuration()
            self.assertEqual(writes[-2:], [(0x10, 0x9d), (0x09, 0x02)])

    def test_board_charge_profile_limits_and_register_recovery(self):
        registers = {0x01: 0x04ec, 0x0a: 0xa3}

        def write(address, register, hi, lo):
            self.assertEqual((address, register), ("w3@0x6b", "0x01"))
            registers[0x01] = int(hi, 16) * 256 + int(lo, 16)

        with TemporaryDirectory() as directory:
            profile = Path(directory) / "bq25792-charge.json"
            with patch.object(adc, "load_device_charge_profile", side_effect=lambda: json.loads(profile.read_text()) if profile.exists() else None), \
                    patch.object(adc, "read", side_effect=lambda reg, *args: registers[reg]), \
                    patch.object(adc, "transfer", side_effect=write) as transfer:
                self.assertIsNone(adc.apply_charge_voltage())
                transfer.assert_not_called()
                profile.write_text('{"target_millivolts":12700,"pack_max_millivolts":13050}')
                self.assertEqual(adc.apply_charge_voltage(), 12700)
                transfer.assert_called_once_with("w3@0x6b", "0x01", "0x4", "0xf6")
                self.assertEqual(adc.apply_charge_voltage(), 12700)
                self.assertEqual(transfer.call_count, 1)
                registers.update({0x01: 0x04ec, 0x0a: 0x43})
                with self.assertRaisesRegex(RuntimeError, "3S"):
                    adc.apply_charge_voltage()
                profile.write_text('{"target_millivolts":12700,"pack_max_millivolts":12600}')
                with self.assertRaisesRegex(RuntimeError, "电池规格"):
                    adc.apply_charge_voltage()
                self.assertEqual(transfer.call_count, 1)


if __name__ == "__main__":
    unittest.main()
