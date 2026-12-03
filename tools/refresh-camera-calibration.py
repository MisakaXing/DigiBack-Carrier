#!/usr/bin/env python3
"""Read a fresh calibration from a connected back and bind it to new captures."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import time


BASE = Path('/root/phaseone-arm-20261024')
CLI = BASE / 'bin/phaseone'
SERVICE = 'phaseone-viewer.service'
LOG = BASE / 'evidence/continuous/service.stderr'
DROPIN = Path('/etc/systemd/system') / (SERVICE + '.d/90-calibration-refresh.conf')


def systemctl(*args, capture=False):
    return subprocess.run(['systemctl', *args], check=True, text=True,
                          stdout=subprocess.PIPE if capture else None, timeout=30).stdout


def wait_for_binding(offset, fresh, identity, digest):
    deadline = time.monotonic() + 40
    binding = None
    with LOG.open('rb') as log:
        log.seek(offset)
        while time.monotonic() < deadline:
            position = log.tell()
            line = log.readline()
            if not line.endswith(b'\n'):
                log.seek(position)
                time.sleep(0.2)
                continue
            try:
                event = json.loads(line)
            except (ValueError, UnicodeError):
                continue
            if event.get('event') == 'calibration-ready':
                candidate = event['calibration']
                if (candidate.get('identity') == identity and candidate.get('sha256') == digest
                        and Path(candidate['fullblob']).parent == fresh):
                    binding = candidate
            if event.get('event') == 'armed' and binding:
                if int(event['guid'], 16) == identity['guid']:
                    return binding, event
    raise RuntimeError('No confirmed fresh calibration binding and armed event')


def refresh(device):
    previous = DROPIN.read_bytes() if DROPIN.exists() else None
    old_env = systemctl('show', SERVICE, '-p', 'Environment', '--value', capture=True)
    old_dir = next((Path(item.split('=', 1)[1]) for item in reversed(shlex.split(old_env))
                    if item.startswith('PHASEONE_CALIBRATION_DIR=')), BASE / 'calibration')
    versions = BASE / 'calibration-versions'
    versions.mkdir(exist_ok=True)
    fresh = Path(tempfile.mkdtemp(prefix='camera-read-', dir=versions))
    print(f'Fresh calibration directory: {fresh}', flush=True)
    switched = False
    try:
        systemctl('stop', SERVICE)
        result = subprocess.check_output([str(CLI), 'fetch-calibration', '--device', device,
                                          '--output', str(fresh)], timeout=90, text=True)
        (fresh / 'download.json').write_text(result)
        download = json.loads(result)
        identity = download['identity']
        serial = identity['serial']
        if download['cache_hit'] is not False or not re.fullmatch(r'[A-Za-z0-9_-]+', serial):
            raise RuntimeError('Expected a fresh calibration read with a valid camera serial')
        profile = fresh / (serial + '.json')
        blob = profile.with_suffix('.bin').read_bytes()
        digest = hashlib.sha256(blob).hexdigest()
        parsed = json.loads(profile.read_text())
        if (len(blob) != identity['length'] or digest != download['sha256']
                or parsed['calibration_sha256'] != digest or parsed['calibration_identity'] != identity):
            raise RuntimeError('Calibration identity, length or SHA-256 mismatch')
        old_blob = old_dir / (serial + '.bin')
        old_bytes = old_blob.read_bytes() if old_blob.is_file() else None
        summary = {'identity': identity, 'sha256': digest, 'defect_records': len(parsed['defects']),
                   'unhandled_defect_types': parsed['unhandled_defect_types'],
                   'old_sha256': hashlib.sha256(old_bytes).hexdigest() if old_bytes is not None else None,
                   'same_as_previous': blob == old_bytes if old_bytes is not None else None,
                   'profile': str(profile)}
        (fresh / 'comparison.json').write_text(json.dumps(summary, indent=2) + '\n')
        DROPIN.parent.mkdir(parents=True, exist_ok=True)
        staged = DROPIN.with_suffix('.tmp')
        staged.write_text(f'[Service]\nEnvironment="PHASEONE_CALIBRATION_DIR={fresh}"\n')
        os.replace(staged, DROPIN)
        switched = True
        os.sync()
        systemctl('daemon-reload')
        offset = LOG.stat().st_size if LOG.exists() else 0
        systemctl('start', SERVICE)
        binding, armed = wait_for_binding(offset, fresh, identity, digest)
        summary.update(binding=binding, armed=armed)
        (fresh / 'applied.json').write_text(json.dumps(summary, indent=2) + '\n')
        os.sync()
    except BaseException:
        if switched:
            systemctl('stop', SERVICE)
            if previous is None:
                DROPIN.unlink()
            else:
                staged = DROPIN.with_suffix('.tmp')
                staged.write_bytes(previous)
                os.replace(staged, DROPIN)
            systemctl('daemon-reload')
        systemctl('start', SERVICE)
        raise
    print(json.dumps(summary, indent=2), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', default='/dev/fw1')
    args = parser.parse_args()
    if os.geteuid() != 0 or not CLI.is_file() or not Path(args.device).is_char_device():
        parser.error('Run as root on the Pi with the camera device connected')
    with (BASE / '.calibration-refresh.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        refresh(args.device)


if __name__ == '__main__':
    main()
