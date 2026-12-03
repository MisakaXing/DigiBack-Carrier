"""Regression cases for boot orientation, external modes and letterbox geometry."""
import importlib.util
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location(
    'display_control', Path(__file__).parents[1] / 'modules/appliance/display-control.py')
display = importlib.util.module_from_spec(spec)
spec.loader.exec_module(display)
spec = importlib.util.spec_from_file_location(
    'panel_config', Path(__file__).with_name('ts1f-display-config.py'))
panel_config = importlib.util.module_from_spec(spec)
spec.loader.exec_module(panel_config)


def mode(size, rate='60.00', preferred=False):
    return {'mode': size, 'rate': rate, 'preferred': preferred, 'current': False}


def edid_with_native_size(width, height):
    edid = bytearray(128)
    edid[:8] = bytes.fromhex('00 ff ff ff ff ff ff 00')
    edid[24] = 2
    edid[54] = 1
    edid[56] = width & 0xff
    edid[58] = (width >> 8) << 4
    edid[59] = height & 0xff
    edid[61] = (height >> 8) << 4
    return bytes(edid)


class HdmiTest(unittest.TestCase):
    def test_preferred_720p_beats_1080p(self):
        port = {'modes': [mode('1920x1080'), mode('1280x720', preferred=True)]}
        self.assertEqual(display.ranked_modes(port, b'')[0]['mode'], '1280x720')

    def test_4k_edid_falls_back_to_1080p(self):
        port = {'modes': [mode('3840x2160', preferred=True), mode('1920x1080', '59.94'),
                          mode('1280x720', preferred=True), mode('1920x1080')]}
        ranked = display.ranked_modes(port, edid_with_native_size(3840, 2160))
        self.assertEqual([m['mode'] for m in ranked], ['1920x1080', '1920x1080', '1280x720'])
        self.assertEqual(ranked[0]['rate'], '60.00')

    def test_4k_edid_falls_back_when_native_filtered_out(self):
        port = {'modes': [mode('1280x720', preferred=True), mode('1920x1080')]}
        self.assertEqual(display.ranked_modes(port, edid_with_native_size(3840, 2160))[0]['mode'],
                         '1920x1080')

    def test_try_other_native_refresh_before_lower_resolution(self):
        port = {'modes': [mode('1280x1024', '60.02', preferred=True),
                          mode('1280x1024', '75.02'), mode('1280x720')]}
        modes = display.automatic_modes(port, b'')
        self.assertEqual([m['rate'] for m in modes], ['60.02', '75.02', '60.00'])

    def test_fit_720p(self):
        transform, fb, padded = display.fit_transform((1920, 1080, 0, 0), mode('1280x720'))
        self.assertEqual(list(map(float, transform.split(','))), [1.5, 0, 0, 0, 1.5, 0, 0, 0, 1])
        self.assertEqual(fb, (1920, 1080))
        self.assertFalse(padded)

    def test_5_by_4_top_and_bottom_bars(self):
        transform, fb, padded = display.fit_transform((1920, 1080, 0, 0), mode('1280x1024'))
        self.assertEqual(list(map(float, transform.split(','))), [1.5, 0, 0, 0, 1.5, -228, 0, 0, 1])
        self.assertEqual(fb, (1920, 1308))
        self.assertTrue(padded)

    def test_wider_than_16_by_9_gets_left_and_right_bars(self):
        transform, _, padded = display.fit_transform((1920, 1080, 0, 0), mode('1920x800'))
        sx, _, x, _, sy, y, *_ = map(float, transform.split(','))
        self.assertEqual(sx, sy)
        self.assertAlmostEqual(x, -336)
        self.assertAlmostEqual(y, 0)
        self.assertTrue(padded)

    def test_runtime_connection_waits_for_consent_and_rejects_stale_token(self):
        sink = ('connected', b'first display')
        with TemporaryDirectory() as directory, \
                patch.object(display, 'HDMI_STATE', Path(directory) / 'state.json'), \
                patch.object(display, 'DISPLAY_LOCK', str(Path(directory) / 'lock')), \
                patch.object(display, 'xrandr', return_value='HDMI-1 connected'), \
                patch.object(display, 'hdmi_command') as mirror:
            self.assertEqual(display.on_hotplug(sink), 'awaiting-consent')
            token = display.connection_state()['pending']
            mirror.assert_not_called()
            with patch.object(display, 'sink_snapshot', return_value=('connected', b'new display')):
                with self.assertRaises(RuntimeError):
                    display.hdmi_consent(token, 'allow')
            with patch.object(display, 'sink_snapshot', return_value=sink):
                display.hdmi_consent(token, 'allow')
                mirror.assert_called_once_with(['hdmi-mirror', 'auto', 'auto'], sink[1], display.sink_id(sink))
                self.assertTrue(display.hdmi_consent(token, 'deny')['denied'])
            self.assertEqual(display.connection_state()['pending'], '')


class BootOrientationTest(unittest.TestCase):
    def test_reads_only_qsettings_general_reverse_and_defaults_to_normal(self):
        with TemporaryDirectory() as directory:
            config = Path(directory) / 'TouchShell.conf'
            with patch.object(panel_config, 'TOUCH_PREFERENCES', config):
                self.assertFalse(panel_config.saved_reverse())
                config.write_text('[General]\nreverse=true\n[other]\nreverse=false\n')
                self.assertTrue(panel_config.saved_reverse())
                config.write_text('[General]\nreverse=false\n[other]\nreverse=true\n')
                self.assertFalse(panel_config.saved_reverse())
                config.write_text('[General]\nreverse=invalid\n')
                self.assertFalse(panel_config.saved_reverse())

    def test_saved_orientation_controls_panel_and_touch_before_home(self):
        for reverse, initial, expected in ((True, 'left', 'right'), (False, 'right', 'left')):
            with self.subTest(reverse=reverse):
                def output(rotation):
                    return (f'Screen 0: minimum 0 x 0, current 1920 x 1080, maximum 8192 x 8192\n'
                            f'DSI-1 connected primary 1920x1080+0+0 {rotation} (normal left right)')

                previous, current = output(initial), output(expected)
                with patch.object(display, 'xrandr', side_effect=[previous, '', current, current]) as xrandr, \
                        patch.object(display, 'sink_snapshot', return_value=('disconnected', b'')), \
                        patch.object(display, 'connection_state', return_value={}), \
                        patch.object(display, 'record_connection'), \
                        patch.object(panel_config, 'saved_reverse', return_value=reverse), \
                        patch.object(panel_config, 'map_touch', return_value=[]) as touch:
                    self.assertEqual(panel_config.configure(display)['rotation'], expected)
                self.assertEqual(xrandr.call_args_list[1].args,
                                 ('--output', 'DSI-1', '--rotate', expected, '--primary'))
                touch.assert_called_once_with(list(panel_config.rotation_matrix(expected)))

    def test_hdmi_only_boot_uses_inverted_when_saved(self):
        previous = ('Screen 0: minimum 0 x 0, current 1920 x 1080, maximum 8192 x 8192\n'
                    'HDMI-1 connected primary 1920x1080+0+0 (normal left inverted right)\n'
                    '   1920x1080  60.00*+')
        current = previous.replace('0+0 (normal', '0+0 inverted (normal')
        with patch.object(display, 'xrandr', side_effect=[previous, previous, '', current]) as xrandr, \
                patch.object(display, 'sink_snapshot', return_value=('connected', b'EDID')), \
                patch.object(display, 'connection_state', return_value={}), \
                patch.object(display, 'record_connection'), \
                patch.object(display, 'enable_mirror', return_value=display.outputs(previous)['HDMI-1']), \
                patch.object(panel_config, 'saved_reverse', return_value=True), \
                patch.object(panel_config, 'map_touch', return_value=[]) as touch:
            self.assertEqual(panel_config.configure(display)['rotation'], 'inverted')
        self.assertEqual(xrandr.call_args_list[2].args,
                         ('--output', 'HDMI-1', '--rotate', 'inverted', '--primary'))
        touch.assert_called_once_with(list(panel_config.rotation_matrix('inverted')))


if __name__ == '__main__':
    unittest.main()
