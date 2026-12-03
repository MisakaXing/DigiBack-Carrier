#!/usr/bin/env python3
"""Configure the TS1F's boot display and map Goodix to the internal panel."""
import ctypes as C
from configparser import ConfigParser, Error as ConfigError
import fcntl
import importlib.util
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import time


TOUCH_PREFERENCES = Path('/root/.config/PhaseOne/TouchShell.conf')


def saved_reverse():
    prefs = ConfigParser(interpolation=None, strict=False)
    try:
        prefs.read_string(TOUCH_PREFERENCES.read_text(errors='replace'))
    except (OSError, ConfigError):
        return False
    return prefs.get('General', 'reverse', fallback='false') == 'true'


def rotation_matrix(rotation):
    return {
        'left': (0., -1., 1., 1., 0., 0., 0., 0., 1.),
        'right': (0., 1., 0., -1., 0., 1., 0., 0., 1.),
        'inverted': (-1., 0., 1., 0., -1., 1., 0., 0., 1.),
        'normal': (1., 0., 0., 0., 1., 0., 0., 0., 1.),
    }[rotation]


def map_touch(matrix):
    class Device(C.Structure):
        _fields_ = [('id', C.c_int), ('name', C.c_char_p), ('use', C.c_int),
                    ('attachment', C.c_int), ('enabled', C.c_int),
                    ('classes', C.c_int), ('class_info', C.c_void_p)]
    x = C.CDLL('libX11.so.6')
    xi = C.CDLL('libXi.so.6')
    x.XOpenDisplay.argtypes = [C.c_char_p]
    x.XOpenDisplay.restype = C.c_void_p
    x.XInternAtom.argtypes = [C.c_void_p, C.c_char_p, C.c_int]
    x.XInternAtom.restype = C.c_ulong
    x.XSync.argtypes = [C.c_void_p, C.c_int]
    x.XCloseDisplay.argtypes = [C.c_void_p]
    x.XFree.argtypes = [C.c_void_p]
    xi.XIQueryDevice.argtypes = [C.c_void_p, C.c_int, C.POINTER(C.c_int)]
    xi.XIQueryDevice.restype = C.POINTER(Device)
    xi.XIFreeDeviceInfo.argtypes = [C.POINTER(Device)]
    xi.XIChangeProperty.argtypes = [C.c_void_p, C.c_int, C.c_ulong, C.c_ulong,
                                  C.c_int, C.c_int, C.c_void_p, C.c_int]
    xi.XIGetProperty.argtypes = [C.c_void_p, C.c_int, C.c_ulong, C.c_long, C.c_long,
                               C.c_int, C.c_ulong, C.POINTER(C.c_ulong), C.POINTER(C.c_int),
                               C.POINTER(C.c_ulong), C.POINTER(C.c_ulong), C.POINTER(C.c_void_p)]
    display = x.XOpenDisplay(None)
    if not display:
        raise RuntimeError('Cannot open configured X display')
    devices = None
    errors = []
    handler_type = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p)
    handler = handler_type(lambda *_: errors.append('X input property error') or 0)
    x.XSetErrorHandler.argtypes = [handler_type]
    x.XSetErrorHandler(handler)
    applied = []
    try:
        n = C.c_int()
        devices = xi.XIQueryDevice(display, 0, C.byref(n))
        if not devices:
            raise RuntimeError('Cannot enumerate XI input devices')
        atom = x.XInternAtom(display, b'Coordinate Transformation Matrix', 1)
        float_atom = x.XInternAtom(display, b'FLOAT', 1)
        for i in range(n.value):
            d = devices[i]
            name = (d.name or b'').decode(errors='replace')
            # A capacitive panel can expose both a pointer and a keyboard with
            # the same name. The keyboard has no coordinate-transform property.
            if 'Goodix' not in name or not d.enabled or d.use != 3:
                continue
            if not atom or not float_atom:
                raise RuntimeError('Touch transformation property unavailable')
            # XI2 uses packed 32-bit items even on LP64 (unlike XChangeProperty).
            # libXi/src/XIProperties.c uses Data/_XReadPad, not Data32/_XRead32.
            bits = [struct.unpack('=I', struct.pack('=f', v))[0] for v in matrix]
            data = (C.c_uint32 * 9)(*bits)
            xi.XIChangeProperty(display, d.id, atom, float_atom, 32, 0, data, 9)
            x.XSync(display, 0)
            if errors:
                raise RuntimeError('; '.join(errors))
            actual_type, fmt = C.c_ulong(), C.c_int()
            count, remaining, result = C.c_ulong(), C.c_ulong(), C.c_void_p()
            rc = xi.XIGetProperty(display, d.id, atom, 0, 9, 0, float_atom,
                                 C.byref(actual_type), C.byref(fmt), C.byref(count),
                                 C.byref(remaining), C.byref(result))
            try:
                if rc or fmt.value != 32 or count.value != 9 or actual_type.value != float_atom:
                    raise RuntimeError('Touch matrix readback failed')
                values = C.cast(result, C.POINTER(C.c_uint32))
                readback = [struct.unpack('=f', struct.pack('=I', values[k] & 0xffffffff))[0]
                            for k in range(9)]
                if any(abs(a-b) > 1e-6 for a, b in zip(readback, matrix)):
                    raise RuntimeError('Touch matrix differs from requested rotation')
                applied.append({'name': name, 'device_id': d.id, 'matrix': readback})
            finally:
                if result:
                    x.XFree(result)
    finally:
        if devices:
            xi.XIFreeDeviceInfo(devices)
        x.XCloseDisplay(display)
    return applied


def update_touch(current, output, rotation):
    screen = re.search(r'current (\d+) x (\d+)', current)
    viewport = re.search(r'^'+re.escape(output)+r' connected(?: primary)? (\d+)x(\d+)\+(\d+)\+(\d+)', current, re.M)
    if not screen or not viewport:
        raise RuntimeError('Cannot determine the selected display viewport')
    w, h, ox, oy = map(int, viewport.groups())
    sw, sh = map(int, screen.groups())
    m = list(rotation_matrix(rotation))
    m[:3] = [m[0]*w/sw, m[1]*w/sw, m[2]*w/sw+ox/sw]
    m[3:6] = [m[3]*h/sh, m[4]*h/sh, m[5]*h/sh+oy/sh]
    return map_touch(m)


def configure(helper):
    ports = helper.outputs(helper.xrandr('--query'))
    dsi = helper.port_by_type(ports, 'DSI-')
    hdmi = helper.port_by_type(ports, 'HDMI-')
    panel = dsi and dsi['connected']
    external = hdmi and hdmi['connected']
    snapshot = helper.sink_snapshot()
    saved = helper.connection_state()
    first_setup = not saved
    approved = first_setup or (saved.get('approved') and saved.get('sink') == helper.sink_id(snapshot))
    if not panel and not external:
        return {'configured': False, 'reason': 'no display connected'}
    reverse = saved_reverse()
    if panel:
        output, rotation = dsi['connector'], 'right' if reverse else 'left'
        needs_mode = dsi['geometry'] != [1920, 1080, 0, 0]
        if needs_mode:
            if dsi['geometry']:
                helper.xrandr('--output', output, '--off')
                time.sleep(2)
            command = ['--output', output, '--mode', '1080x1920', '--rotate', rotation,
                       '--pos', '0x0', '--primary', '--fb', '1920x1080']
            if hdmi and hdmi['geometry']:
                command += ['--output', hdmi['connector'], '--off']
            helper.xrandr(*command)
        else:
            if external and hdmi['geometry'] and (first_setup or not approved):
                helper.disable_hdmi(hdmi, dsi)
            if dsi['rotation'] != rotation:
                helper.xrandr('--output', output, '--rotate', rotation, '--primary')
            elif not dsi['primary']:
                helper.xrandr('--output', output, '--primary')
        dsi = helper.outputs(helper.xrandr('--current'))[output]
    else:
        output, rotation = hdmi['connector'], 'inverted' if reverse else 'normal'
    result = {'configured': True, 'output': output, 'rotation': rotation, 'hdmi_mirror': False}
    if external and (approved or not panel):
        try:
            active = helper.outputs(helper.xrandr('--current'))[hdmi['connector']]
            if first_setup or not active['geometry']:
                active = helper.enable_mirror(hdmi, dsi if panel else None, 'auto', 'auto', snapshot[1])
            if not panel and active['rotation'] != rotation:
                helper.xrandr('--output', output, '--rotate', rotation, '--primary')
            result['hdmi_mirror'] = bool(panel)
            result['hdmi_mode'] = next(item for item in active['modes'] if item['current'])
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            if not panel:
                raise
            helper.disable_hdmi(hdmi, dsi)
            result['hdmi_error'] = str(error)
    if first_setup:
        helper.record_connection(snapshot, approved=bool(result['hdmi_mirror']))
    current = helper.xrandr('--current')
    active = helper.outputs(current)[output]
    if active['rotation'] != rotation:
        raise RuntimeError(f'{output} rotation is {active["rotation"]}, expected {rotation}')
    result['viewport'] = active['geometry']
    result['touch'] = update_touch(current, output, rotation)
    return result


def main():
    path = os.environ.get('PHASEONE_DISPLAY_HELPER', '/usr/local/lib/phaseone/display-control.py')
    spec = importlib.util.spec_from_file_location('phaseone_display_control', path)
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    with open(helper.DISPLAY_LOCK, 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        result = configure(helper)
    print(json.dumps({'event': 'display-config', **result}, ensure_ascii=False))


if __name__ == '__main__':
    main()
