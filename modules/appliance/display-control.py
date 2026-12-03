#!/usr/bin/env python3
"""Control the TS1F's X11 outputs and follow HDMI connector changes."""
import fcntl
import hashlib
import importlib.util
import json
import math
from pathlib import Path
import re
import select
import socket
import subprocess
import sys
import time
import uuid

# HDMI is on VP1. Its scanout is limited to 2048 pixels per axis by this BSP.
VP1_LIMIT = 2048
HDMI_CAP_PATH = '/sys/class/drm/card*-HDMI-A-*'
DISPLAY_LOCK = '/run/phaseone-display.lock'
HDMI_STATE = Path('/run/phaseone-hdmi.json')
PANEL_CONFIG = '/userdata/phaseone/ts1f-display-config.py'


def xrandr(*args):
    return subprocess.check_output(['xrandr', *args], text=True, stderr=subprocess.PIPE, timeout=5)


def outputs(current):
    ports = {}
    port = None
    for line in current.splitlines():
        header = re.match(r'^(\S+) (connected|disconnected)\b(.*)', line)
        if header:
            name, connection, details = header.groups()
            geometry = re.search(r'(\d+)x(\d+)\+(-?\d+)\+(-?\d+)(?: (left|right|inverted))?', details)
            port = ports[name] = {
                'connector': name, 'connected': connection == 'connected',
                'geometry': list(map(int, geometry.groups()[:4])) if geometry else [],
                'rotation': (geometry[5] or 'normal') if geometry else 'normal',
                'primary': bool(re.search(r'\bprimary\b', details)),
                'modes': [],
            }
        elif port and port['connected']:
            mode = re.match(r'^\s+(\d+x\d+)\s+(.*)', line)
            if mode:
                for rate, flags in re.findall(r'([0-9]+(?:\.[0-9]+)?)([*+]*)', mode[2]):
                    port['modes'].append({'mode': mode[1], 'rate': rate,
                                          'current': '*' in flags, 'preferred': '+' in flags})
    return ports


def port_by_type(ports, prefix):
    return next((port for name, port in ports.items() if name.startswith(prefix)), None)


def sink_snapshot():
    connector = next(Path('/').glob(HDMI_CAP_PATH.lstrip('/')), None)
    if connector is None:
        return 'unknown', b''
    try:
        status = (connector / 'status').read_text().strip()
        return status, (connector / 'edid').read_bytes() if status == 'connected' else b''
    except OSError:
        return 'unknown', b''


def sink_id(snapshot):
    return hashlib.sha256(snapshot[1]).hexdigest() if snapshot[0] == 'connected' else snapshot[0]


def connection_state():
    try:
        return json.loads(HDMI_STATE.read_text())
    except (OSError, ValueError):
        return {}


def record_connection(snapshot, *, approved=False, pending=''):
    state = {'sink': sink_id(snapshot), 'approved': approved, 'pending': pending}
    temporary = HDMI_STATE.with_suffix('.next')
    temporary.write_text(json.dumps(state))
    temporary.replace(HDMI_STATE)


def preferred_edid_size(edid):
    # The base EDID preferred DTD can disappear from RandR's mode list after
    # the kernel filters modes that exceed VP1's width.
    if len(edid) < 128 or edid[:8] != bytes.fromhex('00 ff ff ff ff ff ff 00'):
        return None
    timing = edid[54:72]
    if edid[24] & 2 and any(timing[:2]):
        return timing[2] | ((timing[4] & 0xf0) << 4), timing[5] | ((timing[7] & 0xf0) << 4)
    return None


def mode_size(mode):
    return tuple(map(int, mode['mode'].split('x')))


def available_modes(port):
    return [mode for mode in port['modes'] if max(mode_size(mode)) <= VP1_LIMIT]


def ranked_modes(port, edid):
    preferred = preferred_edid_size(edid)
    if preferred is None:
        preferred = next((mode_size(mode) for mode in port['modes'] if mode['preferred']), None)
    modes = available_modes(port)

    def order(mode):
        size = mode_size(mode)
        return (size != preferred, size != (1920, 1080), -size[0] * size[1],
                not mode['preferred'], abs(float(mode['rate']) - 60))

    # Ignore repeated mode/rate entries from CTA and DTD at the same timing.
    timings = {}
    for mode in sorted(modes, key=order):
        timings.setdefault((mode['mode'], mode['rate']), mode)
    return list(timings.values())


def automatic_modes(port, edid):
    ranked = ranked_modes(port, edid)
    if not ranked:
        return []
    first = ranked[0]
    alternate = next((item for item in ranked if item['mode'] == first['mode']
                      and abs(float(item['rate']) - float(first['rate'])) >= 1), None)
    fallbacks = {}
    for item in ranked:
        if item['mode'] != first['mode']:
            fallbacks.setdefault(item['mode'], item)
    return [first] + ([alternate] if alternate else []) + list(fallbacks.values())[:2]


def fit_transform(viewport, mode):
    width, height, x, y = viewport
    out_width, out_height = mode_size(mode)
    scale = max(width / out_width, height / out_height)
    offset_x = (width - out_width * scale) / 2
    offset_y = (height - out_height * scale) / 2
    # Keep the panel at its current origin. Outside the panel, XRender
    # samples black and the positive side is backed by the black X root.
    transform = 'none' if scale == 1 and offset_x == offset_y == 0 else (
        f'{scale:.12f},0,{offset_x:.12f},0,{scale:.12f},{offset_y:.12f},0,0,1')
    # Round outward as RandR does for a non-integer transformed edge.
    fb = (x + max(width, math.ceil(out_width * scale + offset_x)),
          y + max(height, math.ceil(out_height * scale + offset_y)))
    return transform, fb, offset_x < 0 or offset_y < 0


def check_scanout_clock():
    # The vendor driver can accept a mode even when the VP1 clock rounds to
    # a different rate. These readbacks are available on the TS1F BSP.
    try:
        hdmi = Path('/sys/kernel/debug/dw-hdmi/status').read_text()
        actual = int(Path('/sys/kernel/debug/clk/dclk_vop1/clk_rate').read_text())
    except (OSError, ValueError):
        return
    expected = re.search(r'Pixel Clk:\s*(\d+)Hz', hdmi)
    if expected and abs(actual - int(expected[1])) > int(expected[1]) / 200:
        raise RuntimeError(f'HDMI 像素时钟需要 {expected[1]} Hz，实际为 {actual} Hz')


def enable_mirror(hdmi, dsi, mode, rate, edid):
    modes = automatic_modes(hdmi, edid) if mode == 'auto' else [
        item for item in available_modes(hdmi) if item['mode'] == mode and item['rate'] == rate]
    if not modes:
        raise RuntimeError('外接屏没有报告可用的分辨率和刷新率')
    errors = []
    for selected in modes:
        command = ['--output', hdmi['connector'], '--mode', selected['mode'],
                   '--rate', selected['rate'], '--rotate', 'normal']
        if dsi and dsi['geometry']:
            transform, (width, height), padded = fit_transform(dsi['geometry'], selected)
            x, y = dsi['geometry'][2:]
            if padded:
                subprocess.run(['xsetroot', '-solid', 'black'], check=True, timeout=5)
            command += ['--pos', f'{x}x{y}', '--transform', transform,
                        '--fb', f'{width}x{height}']
        else:
            command += ['--transform', 'none', '--primary', '--pos', '0x0']
        try:
            xrandr(*command)
            check_scanout_clock()
            result = outputs(xrandr('--current'))[hdmi['connector']]
            if not any(item['mode'] == selected['mode'] and item['current'] for item in result['modes']):
                raise RuntimeError('系统没有切到所选模式')
            return result
        except (RuntimeError, subprocess.SubprocessError) as error:
            details = (getattr(error, 'stderr', None) or str(error)).strip()
            errors.append(f"{selected['mode']} @ {selected['rate']} Hz: {details}")
    raise RuntimeError('\n'.join(errors))


def disable_hdmi(hdmi, dsi):
    if not dsi or not dsi['geometry']:
        raise RuntimeError('内屏尚未启用')
    width, height, x, y = dsi['geometry']
    xrandr('--output', hdmi['connector'], '--off', '--fb', f'{x+width}x{y+height}')


def panel_config():
    spec = importlib.util.spec_from_file_location('ts1f_panel', PANEL_CONFIG)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def hdmi_status(hdmi):
    return {**hdmi, 'modes': available_modes(hdmi)} if hdmi else {
        'connected': False, 'geometry': [], 'modes': []}


def hdmi_command(args, edid=None, expected_sink=None):
    ports = outputs(xrandr('--query'))
    hdmi = port_by_type(ports, 'HDMI-')
    if args == ['hdmi-status']:
        return hdmi_status(hdmi)
    if not hdmi or not hdmi['connected']:
        raise RuntimeError('未检测到 HDMI 显示器')
    dsi = port_by_type(ports, 'DSI-')
    if args == ['hdmi-off']:
        disable_hdmi(hdmi, dsi)
        record_connection(sink_snapshot())
    elif len(args) == 3 and args[0] == 'hdmi-mirror':
        if edid is None:
            _, edid = sink_snapshot()
        try:
            enable_mirror(hdmi, dsi, *args[1:], edid)
        except RuntimeError:
            if dsi and dsi['geometry']:
                disable_hdmi(hdmi, dsi)
                panel_config().update_touch(xrandr('--current'), dsi['connector'], dsi['rotation'])
            raise
    else:
        raise RuntimeError('未知的 HDMI 操作')
    current = xrandr('--current')
    if dsi and dsi['geometry']:
        panel_config().update_touch(current, dsi['connector'], dsi['rotation'])
    if args[0] == 'hdmi-mirror':
        snapshot = sink_snapshot()
        if expected_sink is not None and sink_id(snapshot) != expected_sink:
            if dsi and dsi['geometry']:
                disable_hdmi(hdmi, dsi)
                panel_config().update_touch(xrandr('--current'), dsi['connector'], dsi['rotation'])
            raise RuntimeError('HDMI 连接在切换时发生变化，请重新确认')
        record_connection(snapshot, approved=True)
    return hdmi_status(outputs(current)[hdmi['connector']])


def hdmi_consent(token, answer):
    saved = connection_state()
    snapshot = sink_snapshot()
    if (not token or saved.get('pending') != token or snapshot[0] != 'connected'
            or saved.get('sink') != sink_id(snapshot)):
        raise RuntimeError('HDMI 连接已变化，请重新确认')
    if answer == 'deny':
        record_connection(snapshot)
        return {'denied': True}
    if answer != 'allow':
        raise RuntimeError('未知的 HDMI 确认操作')
    try:
        return hdmi_command(['hdmi-mirror', 'auto', 'auto'], snapshot[1], saved['sink'])
    except (OSError, RuntimeError, subprocess.SubprocessError):
        record_connection(snapshot)
        raise


def on_hotplug(snapshot):
    status, edid = snapshot
    with open(DISPLAY_LOCK, 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if sink_id(snapshot) == connection_state().get('sink'):
            return 'unchanged'
        current = xrandr('--query')
        ports = outputs(current)
        hdmi, dsi = port_by_type(ports, 'HDMI-'), port_by_type(ports, 'DSI-')
        if hdmi and dsi and dsi['geometry']:
            disable_hdmi(hdmi, dsi)
            panel_config().update_touch(xrandr('--current'), dsi['connector'], dsi['rotation'])
        token = uuid.uuid4().hex if status == 'connected' else ''
        record_connection((status, edid), pending=token)
        return 'awaiting-consent' if token else 'disconnected'


def wait_for_drm_event(monitor):
    if not monitor:
        time.sleep(3)
        return
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        readable, _, _ = select.select([monitor], [], [], max(0, deadline - time.monotonic()))
        if not readable:
            return
        fields = monitor.recv(64 * 1024).split(b'\0')
        if b'SUBSYSTEM=drm' in fields and b'HOTPLUG=1' in fields:
            return


def watch():
    try:
        monitor = socket.socket(socket.AF_NETLINK, socket.SOCK_DGRAM, 15)  # kobject uevents
        monitor.bind((0, 1))
    except OSError:
        monitor = None  # Sysfs polling also handles missed events.
    previous = sink_snapshot()
    if sink_id(previous) != connection_state().get('sink'):
        previous = 'unknown', b''  # HPD may have arrived between startup units.
    print(json.dumps({'event': 'hdmi-watch-ready', 'status': previous[0]}), flush=True)
    while True:
        wait_for_drm_event(monitor)
        snapshot = sink_snapshot()
        if snapshot == previous or snapshot[0] not in ('connected', 'disconnected'):
            continue
        # HPD can arrive before EDID or the X server's RandR events are ready.
        time.sleep(0.6)
        snapshot = sink_snapshot()
        if snapshot == previous or snapshot[0] not in ('connected', 'disconnected'):
            continue
        for attempt in range(2):
            try:
                result = on_hotplug(snapshot)
                print(json.dumps({'event': 'hdmi-hotplug', 'status': snapshot[0], 'action': result}), flush=True)
                break
            except (OSError, RuntimeError, subprocess.SubprocessError) as error:
                if attempt == 0:
                    time.sleep(1)
                else:
                    print(json.dumps({'event': 'hdmi-hotplug-failed', 'status': snapshot[0],
                                      'error': str(error)}, ensure_ascii=False), flush=True)
        previous = snapshot


def rotate(reverse):
    ports = outputs(xrandr('--current'))
    dsi, hdmi = port_by_type(ports, 'DSI-'), port_by_type(ports, 'HDMI-')
    if dsi and dsi['connected']:
        output, rotation = dsi, 'right' if reverse else 'left'
    elif hdmi and hdmi['connected']:
        output, rotation = hdmi, 'inverted' if reverse else 'normal'
    else:
        raise RuntimeError('找不到已连接的显示器')
    xrandr('--output', output['connector'], '--rotate', rotation, '--primary')
    devices = panel_config().update_touch(xrandr('--current'), output['connector'], rotation)
    return {'rotation': rotation, 'touch': devices}


def main(args):
    if args == ['hdmi-watch']:
        watch()
        return
    try:
        with open(DISPLAY_LOCK, 'a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            if len(args) == 3 and args[0] == 'hdmi-consent':
                result = hdmi_consent(*args[1:])
            elif args and args[0].startswith('hdmi-'):
                result = hdmi_command(args)
            elif args in (['normal'], ['reverse']):
                result = rotate(args == ['reverse'])
            else:
                raise RuntimeError('未知的显示操作')
        print(json.dumps(result, ensure_ascii=False))
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(json.dumps({'error': getattr(error, 'stderr', None) or str(error)}, ensure_ascii=False))
        raise SystemExit(1)


if __name__ == '__main__':
    main(sys.argv[1:])
