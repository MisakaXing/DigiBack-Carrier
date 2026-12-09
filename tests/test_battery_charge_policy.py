"""Pure/offline + mock register replay. No hardware, no privileged operations."""
import json
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "modules" / "appliance"))
import battery_adc as adc

ID = ('00AABBCCDD', 'e'*64)


def fixture(ref=12500, measured=12500, adc_mv=12600, ceiling=12800, maximum=13050):
    return dict(target_millivolts=12700, pack_max_millivolts=maximum,
                vreg_commissioning=dict(serial=ID[0], silicon_sha256=ID[1],
                nominal_millivolts=12600, safe_register_ceiling_millivolts=ceiling,
                verified_pack_max_millivolts=maximum, cv_register_millivolts=12600,
                cv_adc_millivolts=12600, cv_meter_millivolts=measured,
                calibration_pair=[ref, adc_mv], stable_cv_verified=True, pack_rating_verified=True))


def run(profile, pair=None, identity=ID):
    return adc.compensated_charge_target(profile, profile["target_millivolts"],
            profile["pack_max_millivolts"], pair, identity)


class Policy(unittest.TestCase):
    def test_legacy_profile_never_double_applies_its_manual_trim(self):
        p = dict(target_millivolts=12700, pack_max_millivolts=13050)
        self.assertEqual(run(p, (12470,12558)), 12700)
        self.assertEqual(run(p, None), 12700)

    def test_real_r37_fixture_end_to_end(self):
        with TemporaryDirectory() as td:
            cfg, chip = [Path(td)/x for x in ("device-power.json","id")]
            chip.write_text("123456789abcdef0123456789abcdef0")
            with patch.object(adc,"DEVICE_POWER_CONFIG",cfg), patch.object(adc,"CHIP_ID",chip), \
                 patch.object(adc,"read",return_value=0x04f6), patch.object(adc,"transfer") as wr:
                ident, fp = adc.calibration_identity()
                doc=dict(schema=2,device_serial=ident,chip_id_sha256=fp,
                     measurement=dict(reference_millivolts=12470,adc_millivolts=12558),
                     charge_profile=dict(target_millivolts=12700,pack_max_millivolts=13050))
                cfg.write_text(json.dumps(doc)); cfg.chmod(0o600)
                self.assertEqual(adc.load_voltage_calibration_pair(),(12470,12558))
                self.assertEqual(round(12742*adc.load_voltage_calibration()),12653)
                self.assertEqual(12742-round(12742*adc.load_voltage_calibration()),89)
                self.assertEqual(adc.apply_charge_voltage(),12700)
                wr.assert_not_called()
                commissioned=fixture(12470,12512,12558)
                commissioned["vreg_commissioning"].update(serial=ident,silicon_sha256=fp)
                doc["charge_profile"]=commissioned
                cfg.write_text(json.dumps(doc))
                self.assertEqual(adc.configured_charge_target(),12680)
                self.assertEqual(round(12600*(1-adc.load_voltage_calibration())),88)
                chip.write_text("00000000000000010000000000000002")
                self.assertIsNone(adc.load_voltage_calibration_pair())
                self.assertEqual(adc.load_voltage_calibration(),1.0)
                self.assertIsNone(adc.configured_charge_target())

    def test_three_raw_voltages_do_not_become_three_charge_targets(self):
        # Replay one real factory pair; the register target is not a feedback
        # function of each new battery reading.
        pair=(12470,12558)
        legacy=dict(target_millivolts=12700,pack_max_millivolts=13050)
        for raw,wanted,bias in ((12700,12611,89),(12600,12512,88),(12500,12412,88)):
            with self.subTest(raw=raw):
                shown=round(raw*adc.calibration_factor(*pair))
                self.assertEqual((shown,raw-shown,run(legacy,pair)),(wanted,bias,12700))

    def test_three_independently_verified_terminal_voltages(self):
        # Same 12.60V untrimmed CV setpoint and ADC, separate fixture packs.
        for measured,wanted in ((12700,12500),(12600,12600),(12500,12700)):
            with self.subTest(meter=measured):
                p=fixture(ref=measured,measured=measured,adc_mv=12600)
                self.assertEqual(run(p,(measured,12600)),wanted)
                p["vreg_commissioning"]["stable_cv_verified"]=False
                self.assertEqual(run(p,(measured,12600)),12600)

    def test_three_nominals_each_trim_only_once_from_its_own_base(self):
        for nominal in (12500,12600,12700):
            with self.subTest(nominal=nominal):
                pair=(nominal-100,nominal)
                p=fixture(ref=pair[0],measured=pair[0],adc_mv=pair[1],ceiling=13000)
                p["vreg_commissioning"].update(nominal_millivolts=nominal,
                       cv_register_millivolts=nominal,cv_adc_millivolts=nominal)
                self.assertEqual(run(p,pair),nominal+100)
                self.assertEqual(run(p,pair),nominal+100)
                p["vreg_commissioning"]["safe_register_ceiling_millivolts"]=nominal
                self.assertEqual(run(p,pair),nominal)

    def test_thresholds_and_sign(self):
        for ref,wanted in [(12600,12600),(12521,12600),(12520,12680),(12519,12680),(12511,12680),(12510,12690),(12501,12690),(12500,12700),(12470,12700),
                           (12679,12600),(12680,12520),(12681,12520),(12690,12510),(12699,12510),(12700,12500),(12780,12500)]:
            with self.subTest(ref=ref):
                self.assertEqual(run(fixture(ref,ref), (ref,12600)), wanted)
        self.assertEqual(run(fixture(12470,12512,12558),(12470,12558)),12680)

    def test_no_uplift_without_independent_physical_cv_measurement(self):
        p=fixture()
        for key,value in [('stable_cv_verified',False),('pack_rating_verified',False),
                          ('cv_register_millivolts',12700),('cv_adc_millivolts',12400),
                          ('cv_meter_millivolts',12600),('verified_pack_max_millivolts',15000),
                          ('calibration_pair',[12499,12600]),('silicon_sha256','different')]:
            q=dict(p,vreg_commissioning=dict(p['vreg_commissioning'],**{key:value}))
            with self.subTest(key=key): self.assertEqual(run(q,(12500,12600)),12600)
        self.assertEqual(run(p,None),12600)
        self.assertEqual(run(p,(12500,12600),None),12600)
        self.assertEqual(run(p,(12500,12600),('another',ID[1])),12600)

    def test_submillivolt_boundary_is_not_quantized_up(self):
        # The gauge deficit at 12.6V is ~79.86mV although the independent
        # terminal evidence says 80mV. Below-threshold is still no correction.
        p=fixture(12543,12520,12623)
        self.assertEqual(run(p,(12543,12623)),12600)

    def test_bad_commissioning_type_is_not_a_legacy_profile(self):
        p=fixture()
        for value in (False, 0, None, "yes"):
            with self.assertRaises(RuntimeError):
                run(dict(p,vreg_commissioning=value),(12500,12600))

    def test_pack_target_and_step(self):
        p=fixture(ceiling=12624)
        self.assertEqual(run(p,(12500,12600)),12620)
        p=fixture(ceiling=12600,maximum=12600)
        self.assertEqual(run(p,(12500,12600)),12600)
        p=fixture(); p['vreg_commissioning']['nominal_millivolts']=9999
        with self.assertRaises(RuntimeError): run(p,(12500,12600))

    def test_normal_entry_register_and_readback_does_not_ratchet(self):
        reg={1:1260,10:128}
        def write(_, addr, hi, lo): reg[int(addr,16)]=int(hi,16)*256+int(lo,16)
        with TemporaryDirectory() as td:
            cfg=Path(td)/'profile'; cfg.write_text(json.dumps(fixture()))
            with patch.object(adc,'load_device_charge_profile',side_effect=lambda:json.loads(cfg.read_text())), \
                 patch.object(adc,'calibration_identity',return_value=ID,create=True), \
                 patch.object(adc,'load_voltage_calibration_pair',return_value=(12500,12600),create=True), \
                 patch.object(adc,'read',side_effect=lambda addr,*_:reg[addr]), \
                 patch.object(adc,'transfer',side_effect=write) as wr:
                for _ in range(7): self.assertEqual(adc.apply_charge_voltage(),12700)
                self.assertEqual(reg[1],1270)
                wr.assert_called_once_with('w3@0x6b','0x01','0x4','0xf6')
                reg[1]=1260; reg[10]=64
                with self.assertRaises(RuntimeError): adc.apply_charge_voltage()
                self.assertEqual(wr.call_count,1)
                reg[10]=128; wr.side_effect=lambda *_:None
                with self.assertRaisesRegex(RuntimeError,'读回'): adc.apply_charge_voltage()

    def test_factory_reset_lower_only_exact_readback(self):
        p=fixture()
        regs={1:1270,10:128}
        def write(_,addr,hi,lo): regs[int(addr,16)]=int(hi,16)*256+int(lo,16)
        with patch.object(adc,"calibration_identity",return_value=ID), \
                patch.object(adc,"check_chip") as chip, \
                patch.object(adc,"read",side_effect=lambda reg,*_:regs[reg]) as rd, \
                patch.object(adc,"transfer",side_effect=write) as wr:
            self.assertIsNone(adc.reset_safe_charge_profile(None))
            self.assertIsNone(adc.reset_safe_charge_profile({"target_millivolts":12700}))
            rd.assert_not_called(); chip.assert_not_called()
            self.assertEqual(adc.reset_safe_charge_profile(p),
                             {"target_millivolts":12600,"pack_max_millivolts":13050})
            self.assertEqual(regs[1],1260)
            wr.assert_called_once_with("w3@0x6b","0x01","0x4","0xec")
            for before,expected in [(1260,12600),(1252,12520)]:
                regs[1]=before
                self.assertEqual(adc.reset_safe_charge_profile(p)["target_millivolts"],expected)
                self.assertEqual(wr.call_count,1)
            regs[10]=64; regs[1]=1270
            with self.assertRaisesRegex(RuntimeError,"3S"): adc.reset_safe_charge_profile(p)
            self.assertEqual(wr.call_count,1)
            regs[10]=128; regs[1]=1320
            with self.assertRaisesRegex(RuntimeError,"范围"): adc.reset_safe_charge_profile(p)
            self.assertEqual(wr.call_count,1)
            regs[1]=1270; wr.side_effect=lambda *_:None
            with self.assertRaisesRegex(RuntimeError,"读回"): adc.reset_safe_charge_profile(p)

    def test_factory_entry_cannot_orphan_an_elevated_trim(self):
        with TemporaryDirectory() as td:
            folder=Path(td); chip=folder/"id"; cfg=folder/"device-power.json"
            chip.write_text("123456789abcdef0123456789abcdef0")
            regs={0x48:0x08,0x0a:0x80,0x01:1268}
            def write(_,addr,hi,lo): regs[int(addr,16)]=256*int(hi,16)+int(lo,16)
            with patch.object(adc,"CHIP_ID",chip), patch.object(adc,"DEVICE_POWER_CONFIG",cfg), \
                 patch.object(adc,"SOC_STATE", folder/"soc-cache"), patch.object(adc,"CHARGE_PROFILE",folder/"legacy-charge"), \
                 patch.object(adc,"VOLTAGE_CALIBRATION",folder/"legacy-cal"), \
                 patch.object(adc,"read",side_effect=lambda reg,*_:regs[reg]), \
                 patch.object(adc,"transfer",side_effect=write) as wr:
                serial,chip_hash=adc.calibration_identity()
                commissioned=fixture(12470,12512,12558)
                commissioned["vreg_commissioning"].update(serial=serial,silicon_sha256=chip_hash)
                record=dict(schema=2,device_serial=serial,chip_id_sha256=chip_hash,
                            charge_profile=commissioned,
                            measurement={"reference_millivolts":12470,"adc_millivolts":12558})
                cfg.write_text(json.dumps(record));cfg.chmod(0o600)
                self.assertEqual(adc.apply_charge_voltage(),12680)
                wr.assert_not_called()
                before=cfg.read_bytes()
                wr.side_effect=lambda *_:None
                with self.assertRaisesRegex(RuntimeError,"读回"): adc.reset_device_power_config()
                self.assertEqual(cfg.read_bytes(),before)
                wr.side_effect=write
                reset=adc.reset_device_power_config()
                self.assertTrue(reset["reset"]);self.assertEqual(regs[1],1260)
                self.assertEqual(adc.load_voltage_calibration(),1.0)
                self.assertEqual(adc.apply_charge_voltage(),12600);self.assertEqual(wr.call_count,2)
