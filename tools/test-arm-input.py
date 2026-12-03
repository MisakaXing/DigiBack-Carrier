#!/usr/bin/env python3
"""ARM-only: real uinput -> EGLFS/Qt probe, restoring the viewer afterward."""
from pathlib import Path
import fcntl
import json
import os
import struct
import subprocess
import time

base = Path('/root/phaseone-arm-20261024')
out = base / 'evidence/mouse-models-20261028'
out.mkdir(parents=True, exist_ok=True)
env = dict(os.environ, QT_QPA_PLATFORM='eglfs', QT_QPA_EGLFS_INTEGRATION='eglfs_kms',
           QT_QPA_EGLFS_KMS_CONFIG=str(base / 'eglfs.json'), XDG_RUNTIME_DIR='/run/user/0')
fd = os.open('/dev/uinput', os.O_WRONLY | os.O_NONBLOCK)
for bit in [1, 2]:
    fcntl.ioctl(fd, 0x40045564, bit)  # UI_SET_EVBIT: KEY / REL
for bit in [272, 273, 274]:
    fcntl.ioctl(fd, 0x40045565, bit)
for bit in [0, 1, 8]:
    fcntl.ioctl(fd, 0x40045566, bit)
os.write(fd, struct.pack('=80sHHHHI', b'PhaseOne Qt input verification', 3, 0x1209, 0x1, 1, 0) + bytes(1024))
fcntl.ioctl(fd, 0x5501)  # UI_DEV_CREATE

def event(kind, code, value):
    os.write(fd, struct.pack('=qqHHi', 0, 0, kind, code, value))

results = []
proc = None
subprocess.run(['systemctl', 'stop', 'phaseone-viewer.service'], check=True, timeout=30)
try:
    time.sleep(1)
    for name, evdev in [('default-libinput', False), ('evdev', True)]:
        current = dict(env)
        current['QT_LOGGING_RULES'] = 'qt.qpa.input=true'
        if evdev:
            current['QT_QPA_EGLFS_NO_LIBINPUT'] = '1'
        report = out / (name + '-input-report.json')
        with (out / (name + '-input.log')).open('w') as log:
            proc = subprocess.Popen(['/tmp/phaseone-input-probe', str(report)], env=current,
                                    stdout=log, stderr=subprocess.STDOUT)
            deadline = time.monotonic() + 8
            while not report.exists() and time.monotonic() < deadline and proc.poll() is None:
                time.sleep(.1)
            assert report.exists(), 'Input probe did not start'
            time.sleep(1)
            before = json.loads(report.read_text())
            for _ in range(8):
                event(2, 0, 25);event(2, 1, 15);event(0, 0, 0);time.sleep(.06)
            event(1, 272, 1);event(0, 0, 0);time.sleep(.1)
            event(1, 272, 0);event(0, 0, 0)
            event(2, 8, 1);event(0, 0, 0)
            proc.wait(timeout=18)
            after = json.loads(report.read_text())
            result = {'backend': name, 'before': before, 'after': after,
                      'passed': after['moves'] > before['moves']
                      and after['presses'] > before['presses']
                      and after['releases'] > before['releases']
                      and (after['cursor_x'],after['cursor_y']) != (before['cursor_x'],before['cursor_y'])}
            results.append(result)
            print(json.dumps(result), flush=True)
            proc = None
    (out / 'real-input-pipeline.json').write_text(json.dumps(results, indent=2) + '\n')
finally:
    if proc is not None and proc.poll() is None:
        proc.terminate()
        proc.wait(timeout=5)
    fcntl.ioctl(fd, 0x5502)
    os.close(fd)
    subprocess.run(['systemctl', 'start', 'phaseone-viewer.service'], check=True, timeout=30)
