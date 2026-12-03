#!/usr/bin/env python3
"""Bounded diagnostic supervisor: pause the camera UI on its first new error.

Reads only the service journal. Does not query the back or reset any hardware.
"""
import argparse
import json
import os
from pathlib import Path
import re
import select
import subprocess
import time

SERVICE = 'phaseone-ts1f.service'
PAUSE = Path('/run/systemd/system/phaseone-ts1f.service.d/90-diagnostic-paused.conf')

def capture_error(line):
    try:
        record = json.loads(line)
    except (ValueError, TypeError):
        return None
    return record if isinstance(record, dict) and record.get('event') == 'error' else None

def restart_paused_service(record):
    """Restart only after systemd confirms no higher override enables capture."""
    PAUSE.parent.mkdir(parents=True, exist_ok=True)
    PAUSE.write_text('[Service]\nExecStart=\nExecStart=/userdata/phaseone/build/phaseone-viewer --fullscreen --paused\n')
    subprocess.run(['systemctl', 'daemon-reload'], check=True, timeout=10)
    effective = subprocess.check_output(['systemctl', 'show', SERVICE,
        '--property=ExecStart', '--value'], text=True, timeout=10).strip()
    if '--paused' not in effective or '--capture-iso' in effective:
        with record.open('a') as out:
            out.write(json.dumps({'state': 'stopped-pause-configuration-conflict',
                'unix_ms': round(time.time()*1000), 'effective_exec_start': effective})+'\n')
        return False
    subprocess.run(['systemctl', 'start', '--no-block', SERVICE], check=True, timeout=10)
    with record.open('a') as out:
        out.write(json.dumps({'state': 'paused', 'unix_ms': round(time.time()*1000)})+'\n')
    return True

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, default=600)
    parser.add_argument('--record', type=Path, required=True)
    args = parser.parse_args()
    if not 1 <= args.seconds <= 3600:
        parser.error('--seconds must be 1..3600')
    if args.record.exists():
        parser.error('Choose a new record path')
    initial = subprocess.check_output(['journalctl', '-u', SERVICE, '-n', '1',
        '--show-cursor', '--no-pager', '-o', 'cat'], text=True)
    cursor = re.search(r'^-- cursor: (.+)$', initial, re.M)
    if not cursor:
        raise SystemExit('Cannot establish a journal cursor; reception remains paused')
    follower = subprocess.Popen(['journalctl', '-u', SERVICE, '--after-cursor',
        cursor[1], '-f', '--no-pager', '-o', 'cat'], stdout=subprocess.PIPE)
    args.record.write_text(json.dumps({'state': 'ready', 'pid': os.getpid(),
        'started_unix_ms': round(time.time()*1000), 'maximum_seconds': args.seconds})+'\n')
    pending = b''
    deadline = time.monotonic() + args.seconds
    try:
        while time.monotonic() < deadline:
            if follower.poll() is not None:
                raise RuntimeError('Journal follower exited')
            readable, _, _ = select.select([follower.stdout], [], [], 1)
            if not readable:
                continue
            chunk = os.read(follower.stdout.fileno(), 65536)
            if not chunk:
                raise RuntimeError('Journal stream closed')
            pending += chunk
            while b'\n' in pending:
                line, pending = pending.split(b'\n', 1)
                error = capture_error(line)
                if error is None:
                    continue
                with args.record.open('a') as out:
                    out.write(json.dumps({'state': 'capture-error', 'unix_ms': round(time.time()*1000),
                                          'record': error})+'\n')
                # This process runs outside the camera service cgroup.
                subprocess.run(['systemctl', 'stop', SERVICE], check=True, timeout=40)
                restart_paused_service(args.record)
                return
            if len(pending) > 4*1024*1024:
                raise RuntimeError('Oversized unterminated journal entry')
        with args.record.open('a') as out:
            out.write(json.dumps({'state': 'expired', 'unix_ms': round(time.time()*1000)})+'\n')
    finally:
        follower.terminate()
        try:
            follower.wait(timeout=5)
        except subprocess.TimeoutExpired:
            follower.kill()
            follower.wait()

if __name__ == '__main__':
    main()
