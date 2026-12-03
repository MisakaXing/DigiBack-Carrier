#!/usr/bin/env python3
"""Make the camera terminal visible; do not treat a running process as display proof."""
import argparse
import ctypes
import json
import re
import subprocess
import time

def read_window_tree():
    # xwininfo walks the window tree with multiple requests. A window can go
    # away between requests, especially when the splash hands off to Qt.
    try:
        result = subprocess.run(['xwininfo', '-root', '-tree'], capture_output=True,
                                text=True, timeout=3)
    except subprocess.TimeoutExpired:
        return None
    return result.stdout if result.returncode == 0 else None

def window_stack_position(tree, window):
    """Return the root child containing a client and subtrees stacked above it."""
    entries = [(len(m[1].expandtabs()), int(m[2], 16), m[0])
               for m in re.finditer(r'^([ \t]+)(0x[0-9a-fA-F]+)\s+[^\n]*', tree, re.M)]
    if not entries:
        return None
    root_indent = min(indent for indent, _, _ in entries)
    groups = []
    for indent, identity, line in entries:
        if indent == root_indent:
            groups.append((identity, set(), []))
        if not groups:
            continue
        groups[-1][1].add(identity)
        groups[-1][2].append(line)
    for index, (frame, identities, _) in enumerate(groups):
        if window in identities:
            return frame, ['\n'.join(lines) for _, _, lines in groups[:index]]
    return None

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--timeout', type=float, default=12)
p.add_argument('--settle', type=float, default=12,
               help='Observe late greeter mapping during startup, in seconds')
a = p.parse_args()
# Wake before disabling DPMS. These settings apply to this X server only.
for args in [('dpms', 'force', 'on'), ('-dpms',), ('s', 'off'), ('s', 'noblank')]:
    subprocess.run(['xset', *args], check=True, timeout=3)
deadline = time.monotonic() + a.timeout
while True:
    tree = read_window_tree()
    match = re.search(r'^\s*(0x[0-9a-fA-F]+) "Phase / Field":', tree, re.M) if tree else None
    if match:
        break
    if time.monotonic() >= deadline:
        raise SystemExit('Camera window did not appear')
    time.sleep(.2)
window = int(match[1], 16)
pid = subprocess.check_output(['xprop', '-id', hex(window), '_NET_WM_PID'], timeout=3).decode()
if not re.search(r'=\s*\d+\s*$', pid):
    raise SystemExit('Camera window has no process identity')
x = ctypes.CDLL('libX11.so.6')
x.XOpenDisplay.restype = ctypes.c_void_p
x.XMapRaised.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
x.XSetInputFocus.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
x.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
x.XCloseDisplay.argtypes = [ctypes.c_void_p]
display = x.XOpenDisplay(None)
if not display:
    raise SystemExit('Cannot open configured X display')
try:
    position = window_stack_position(tree, window)
    if position is None:
        raise SystemExit('Camera window disappeared before foreground check')
    frame = position[0]
    x.XMapRaised(display, frame)
    x.XMapRaised(display, window)
    x.XSetInputFocus(display, window, 2, 0)
    x.XSync(display, 0)
    # LightDM can map its greeter AFTER the camera has created its window.
    # Recheck only this bounded startup period, and preserve camera dialogs.
    raises = 1
    settled = time.monotonic() + a.settle
    while time.monotonic() < settled:
        time.sleep(.3)
        stack = read_window_tree()
        if stack is None:
            continue
        position = window_stack_position(stack, window)
        if position is None:
            raise SystemExit('Camera window disappeared during startup')
        frame, above = position
        greeter_above = any('"lightdm-gtk-greeter"' in v for v in above)
        camera_dialog_above = any('("phaseone-viewer" "phaseone-viewer")' in v for v in above)
        if greeter_above and not camera_dialog_above:
            x.XMapRaised(display, frame)
            x.XMapRaised(display, window)
            x.XSetInputFocus(display, window, 2, 0)
            x.XSync(display, 0)
            raises += 1
finally:
    x.XCloseDisplay(display)
print(json.dumps({'event': 'camera_window_foreground', 'window': hex(window),
                  'frame_window': hex(frame),
                  'window_pid': pid.strip(), 'dpms_disabled': True,
                  'startup_settle_seconds': a.settle, 'raise_count': raises,
                  'physical_screen_confirmation_required': True}))
