#!/usr/bin/env python3
"""Bounded application health check, not a camera-exposure readiness test."""
from __future__ import annotations
import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import subprocess
import sys

class HealthError(Exception):
    pass

def need(condition, message):
    if not condition:
        raise HealthError(message)

def capture(argv, timeout=12, **kwargs):
    return subprocess.run(argv, check=True, timeout=timeout, capture_output=True, text=True,
                          stdin=subprocess.DEVNULL, **kwargs)

def module_checks(release):
    script = Path(__file__).with_name('check_release.py')
    result = capture([sys.executable, str(script), str(release), '--with-wb'], timeout=25)
    value = json.loads(result.stdout)
    need(value.get('ok') is True and value.get('wb_checked') is True, 'module smoke check incomplete')
    return value

def service_state(service):
    need(re.fullmatch(r'phaseone-[A-Za-z0-9_-]+\.service', service), 'unexpected service name')
    result = capture(['systemctl', 'show', service, '--property=MainPID,ActiveState,SubState'])
    fields = {}
    for line in result.stdout.splitlines():
        key, separator, value = line.partition('=')
        if separator:
            fields[key] = value
    need(fields.get('ActiveState') == 'active' and fields.get('SubState') == 'running', 'application service is not running')
    pid = fields.get('MainPID', '')
    need(pid.isdigit() and int(pid) > 1, 'application has no valid main PID')
    return int(pid)

def process_identity(pid, release, proc_root=Path('/proc')):
    proc = Path(proc_root) / str(pid)
    executable = os.readlink(proc / 'exe')
    expected = release / 'bin' / 'phaseone-viewer'
    need(expected.is_file() and not expected.is_symlink(), 'release viewer missing or symlink')
    need(executable == str(expected), 'running viewer does not belong to requested release')
    # Only use these two public display coordinates; never emit the environment.
    environment = {}
    for item in (proc / 'environ').read_bytes().split(b'\x00'):
        key, separator, value = item.partition(b'=')
        if separator and key in (b'DISPLAY', b'XAUTHORITY'):
            environment[key.decode()] = value.decode('utf-8', errors='strict')
    arguments = (proc / 'cmdline').read_bytes().split(b'\x00')
    return {'pid': pid, 'executable': executable, 'paused_argument': b'--paused' in arguments}, environment

def display_probe():
    """Run only in a timeout-bounded child so XOpenDisplay cannot hang updater."""
    x11 = ctypes.CDLL('libX11.so.6')
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
    display = x11.XOpenDisplay(None)
    need(bool(display), 'cannot connect to application X display')
    x11.XCloseDisplay(display)

def live_checks(release, service, display=None, xauthority=None):
    pid = service_state(service)
    identity, app_env = process_identity(pid, release)
    selected = display if display is not None else app_env.get('DISPLAY', ':0')
    need(re.fullmatch(r':[0-9]+(?:\.[0-9]+)?', selected), 'only local X display checks are allowed')
    env = os.environ.copy()
    env['DISPLAY'] = selected
    auth = xauthority if xauthority is not None else app_env.get('XAUTHORITY')
    if auth is not None:
        need(Path(auth).is_file(), 'application Xauthority file is unavailable')
        env['XAUTHORITY'] = auth
    else:
        env.pop('XAUTHORITY', None)
    capture([sys.executable, str(Path(__file__).resolve()), '--display-probe'], timeout=8, env=env)
    # Fail if the service restarted while probing X rather than reporting stale PID success.
    need(service_state(service) == pid, 'application restarted during health check')
    final, _ = process_identity(pid, release)
    need(final['executable'] == identity['executable'], 'application executable changed during health check')
    return {**identity, 'service': service, 'display': selected, 'x_connection': True}

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('release', type=Path, nargs='?')
    p.add_argument('--offline', action='store_true', help='check RAW/WB modules only; do not contact systemd/X')
    p.add_argument('--service', default='phaseone-ts1f.service')
    p.add_argument('--display')
    p.add_argument('--xauthority')
    p.add_argument('--display-probe', action='store_true', help=argparse.SUPPRESS)
    a = p.parse_args()
    try:
        if a.display_probe:
            display_probe(); return 0
        need(a.release is not None, 'release directory is required')
        release = a.release.resolve(strict=True)
        need(release.is_dir(), 'release is not a directory')
        modules = module_checks(release)
        live = None if a.offline else live_checks(release, a.service, a.display, a.xauthority)
        print(json.dumps({'ok': True, 'scope': 'offline-modules' if a.offline else 'modules-process-and-display',
                          'modules': modules, 'runtime': live, 'camera_ready_verified': False,
                          'screen_pixels_verified': False, 'physical_display_verified': False}))
        return 0
    except (HealthError, OSError, subprocess.SubprocessError, ValueError, TypeError, AttributeError) as e:
        print(json.dumps({'ok': False, 'error': str(e), 'camera_ready_verified': False}))
        return 1

if __name__ == '__main__':
    raise SystemExit(main())
