#!/usr/bin/env python3
"""Keep reception available without HDMI; restart gracefully when HDMI changes."""
import glob
import json
import os
from pathlib import Path
import signal
import subprocess
import sys


def display_connected():
    paths = glob.glob('/sys/class/drm/card*-*/status')
    return not paths or any(Path(p).read_text().strip() == 'connected' for p in paths)


def viewer_args(binary, options):
    args = [binary] + options
    photos = Path.home() / 'Pictures' / 'PhaseOne'
    metas = []
    for meta in photos.glob('continuous-*/frame-*/meta.json'):
        try:
            info = json.loads(meta.read_text())
            size = int(info['raw_width']) * int(info['raw_height']) * 2
            if size > 0 and (meta.parent / info['raw_file']).stat().st_size == size:
                metas.append(meta)
        except (OSError, ValueError, KeyError, TypeError):
            continue
    if metas:
        latest = max(metas, key=lambda p: (p.stat().st_mtime_ns, str(p)))
        args += ['--initial-meta', str(latest)]
        preview = latest.parent / 'developed.jpg'
        if preview.exists():
            args += ['--preview', str(preview)]
    return args


def main():
    stopping = False
    child = None

    def stop(_signum, _frame):
        nonlocal stopping
        stopping = True
        if child is not None and child.poll() is None:
            child.terminate()

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    requested_platform = os.environ.get('QT_QPA_PLATFORM', 'eglfs')
    while not stopping:
        connected = display_connected()
        environment = dict(os.environ)
        if requested_platform == 'eglfs' and not connected:
            environment['QT_QPA_PLATFORM'] = 'offscreen'
        print('viewer display connected=%s platform=%s' %
              (connected, environment.get('QT_QPA_PLATFORM', requested_platform)),
              file=sys.stderr, flush=True)
        child = subprocess.Popen(viewer_args(sys.argv[1], sys.argv[2:]), env=environment)
        changed = False
        while child.poll() is None:
            try:
                child.wait(timeout=1)
            except subprocess.TimeoutExpired:
                if not changed and not stopping and requested_platform == 'eglfs' and display_connected() != connected:
                    changed = True
                    print('HDMI changed; waiting for receiver cleanup before display switch', file=sys.stderr, flush=True)
                    child.terminate()
        result = child.returncode
        child = None
        if stopping:
            return 0
        if not changed:
            return result if result >= 0 else 128 - result
    return 0


if __name__ == '__main__':
    sys.exit(main())
