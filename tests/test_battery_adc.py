import json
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
        self.soc = self.profile.with_name("soc.json")
        replacement = patch.object(adc, "VOLTAGE_CALIBRATION", self.profile)
        replacement.start()
        self.addCleanup(replacement.stop)
        replacement = patch.object(adc, "SOC_STATE", self.soc)
        replacement.start()
        self.addCleanup(replacement.stop)

    def test_disconnect_overrides_last_charge_phase(self):
        for connected, phase, complete, charging in [
                (True, 3, False, True), (True, 7, True, False),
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

    def test_active_protocol_ignores_capability_bits(self):
        for bits, name in [(0x88, "USB PD"), (0x18, "USB PD EPR"), (4, "QC 3.0"),
                           (2, "QC 2.0"), (1, "BC 1.2"), (0x60, "无快充协议")]:
            with self.subTest(bits=bits), patch.object(adc, "transfer", return_value=bytes([bits])):
                self.assertEqual(adc.protocol(), name)

    def test_input_power_without_net_charge_uses_external_supply_state(self):
        for phase, current, label, external in [
                (3, 0, "电池没有在充电", True), (3, -120, "电池没有在充电", True),
                (3, 415, "恒流充电", False), (7, 0, "已充满", False)]:
            with self.subTest(phase=phase, current=current), \
                    patch.object(adc, "check_chip"), \
                    patch.object(adc, "transfer", return_value=bytes([1, phase << 5])), \
                    patch.object(adc, "protocol", return_value="无快充协议"), \
                    patch.object(adc, "maintain_charger_configuration"), \
                    patch.object(adc, "battery_measurements", return_value={"battery_milliamps": current}):
                result = adc.sample()
                self.assertEqual((result["status"], result["external_power_only"]), (label, external))
                self.assertEqual(result["charging"], current > 0)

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
        self.profile.write_text('{"reference_millivolts":12558,"adc_millivolts":12558}')
        with patch.object(adc, "check_chip"), patch.object(adc, "read", return_value=0), \
                patch.object(adc, "battery_voltage", return_value=12558) as measure:
            result = adc.calibrate_voltage(12470)
        measure.assert_called_once_with(fresh=True)
        self.assertAlmostEqual(result["voltage_calibration_factor"], 0.9929925147316452)
        with patch.object(adc, "read", return_value=0x20), \
                patch.object(adc, "battery_voltage", return_value=12558):
            state = adc.battery_measurements(False)
        self.assertEqual((state["adc_millivolts"], state["millivolts"]), (12558, 12470))
        self.assertAlmostEqual(state["voltage_calibration_factor"], adc.load_voltage_calibration())

    def test_calibration_blocks_any_input_and_rechecks_before_save(self):
        self.profile.write_text('{"reference_millivolts":12470,"adc_millivolts":12558}')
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
        self.assertEqual(list(self.profile.parent.iterdir()), [self.profile])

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

    def test_runtime_remeasures_zero_before_reporting_it(self):
        with patch.object(adc, "read", return_value=0), patch.object(adc, "transfer"), \
                patch.object(adc, "battery_voltage", side_effect=[9680, 9820]) as voltage:
            self.assertEqual(adc.battery_measurements(False)["estimate"], 1)
            self.assertEqual(voltage.call_args.kwargs, {"fresh": True})

    def test_startup_sets_resolution_and_termination_without_resetting_charger(self):
        registers = {0x14: 0x16, 0x2e: 0x3c, 0x09: 0x65, 0x10: 0x95, 0x0f: 0xa2}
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
            self.assertEqual(writes, [(0x14, 0x36), (0x2e, 0x0c), (0x10, 0x9d), (0x09, 0x22)])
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
            with patch.object(adc, "CHARGE_PROFILE", profile), \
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
