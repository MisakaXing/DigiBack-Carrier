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
            cfg, chip, cal = [Path(td)/x for x in ("bq.json","id","cal.json")]
            chip.write_text("123456789abcdef0123456789abcdef0")
            with patch.object(adc,"CHARGE_PROFILE",cfg), patch.object(adc,"CHIP_ID",chip), \
                 patch.object(adc,"VOLTAGE_CALIBRATION",cal), patch.object(adc,"read",return_value=0x04f6), \
                 patch.object(adc,"transfer") as wr:
                ident, fp = adc.calibration_identity()
                cal.write_text(json.dumps(dict(schema=2,device_serial=ident,chip_id_sha256=fp,
                                    reference_millivolts=12470,adc_millivolts=12558)))
                cal.chmod(0o600)
                cfg.write_text('{"target_millivolts":12700,"pack_max_millivolts":13050}')
                self.assertEqual(adc.load_voltage_calibration_pair(),(12470,12558))
                self.assertEqual(round(12742*adc.load_voltage_calibration()),12653)
                self.assertEqual(12742-round(12742*adc.load_voltage_calibration()),89)
                self.assertEqual(adc.apply_charge_voltage(),12700)
                wr.assert_not_called()
                commissioned=fixture(12470,12512,12558)
                commissioned["vreg_commissioning"].update(serial=ident,silicon_sha256=fp)
                cfg.write_text(json.dumps(commissioned))
                self.assertEqual(adc.configured_charge_target(),12600)
                self.assertEqual(round(12600*(1-adc.load_voltage_calibration())),88)
                chip.write_text("00000000000000010000000000000002")
                self.assertIsNone(adc.load_voltage_calibration_pair())
                self.assertEqual(adc.load_voltage_calibration(),1.0)
                self.assertEqual(adc.configured_charge_target(),12600)

    def test_thresholds_and_sign(self):
        for ref,wanted in [(12600,12600),(12501,12600),(12500,12700),(12470,12700),
                           (12699,12600),(12700,12500),(12780,12500)]:
            with self.subTest(ref=ref):
                self.assertEqual(run(fixture(ref,ref), (ref,12600)), wanted)
        self.assertEqual(run(fixture(12470,12512,12558),(12470,12558)),12600)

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
            with patch.object(adc,'CHARGE_PROFILE',cfg), \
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

    def test_full_separates_physical_and_register_coordinates(self):
        s=dict(connected=True,charge_target_millivolts=12700,adc_millivolts=12700,
               millivolts=12255,voltage_calibration_factor=.965,battery_milliamps=10)
        with patch.object(adc,'read',return_value=1270):
            self.assertTrue(adc.confirmed_full(s,7))
            for field,value in [('charger_phase',0),('millivolts',11600),('adc_millivolts',11800),
                                ('voltage_calibration_factor',float('nan')),('battery_milliamps',900)]:
                if field=='charger_phase': self.assertFalse(adc.confirmed_full(s,0))
                else: self.assertFalse(adc.confirmed_full(dict(s,**{field:value}),7))
        with patch.object(adc,'read',return_value=1260): self.assertFalse(adc.confirmed_full(s,7))
