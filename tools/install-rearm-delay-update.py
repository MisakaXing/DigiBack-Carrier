#!/usr/bin/env python3
"""ARM-only, staged installation of the tested capture cooldown update."""
from pathlib import Path
from datetime import datetime, timezone
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile

base = Path('/root/phaseone-arm-20261024')
release = (base / 'current').resolve()
evidence = base / 'evidence/rearm-delay-20261028'
evidence.mkdir(parents=True, exist_ok=True)
source_backup = base / 'source-before-rearm-delay-20261028.tgz'

def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def replace(source, target):
    staged = target.with_name(target.name + '.delay-new')
    shutil.copy2(source, staged)
    staged.chmod(0o755)
    with staged.open('rb') as stream:
        os.fsync(stream.fileno())
    os.replace(staged, target)

if sys.argv[1] == 'prepare':
    assert not source_backup.exists(), 'Preparation already performed; preserve backup'
    with tarfile.open('/tmp/phaseone-delay-source.tgz') as archive:
        for m in archive.getmembers():
            p = Path(m.name)
            assert not p.is_absolute() and '..' not in p.parts
            assert m.isdir() or m.isfile()
            assert p.parts[0] in ['src', 'native', 'tests', 'qt', 'tools', 'Cargo.toml', 'Cargo.lock', 'build.rs']
        with tarfile.open(source_backup, 'w:gz') as old:
            for name in ['src', 'native', 'tests', 'qt/main.cpp', 'tools/build-wb-ui-test.py', 'Cargo.toml', 'Cargo.lock', 'build.rs']:
                if (release / name).exists():
                    old.add(release / name, arcname=name)
        archive.extractall(release)
    with (evidence / 'arm-qt-build.log').open('w') as log:
        subprocess.run(['cmake', '--build', str(release / 'build/final'), '--parallel', '2', '--target', 'phaseone-viewer'],
                       cwd=release, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=900)
    with (evidence / 'arm-ui-test-build.log').open('w') as log:
        subprocess.run(['python3', 'tools/build-wb-ui-test.py', '--build-dir', 'build/final',
                        '--source', 'tests/keyboard_ui.cpp', '--output', str(evidence / 'keyboard-delay-test')],
                       cwd=release, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=300)
    env = os.environ.copy()
    env['QT_QPA_PLATFORM'] = 'offscreen'
    with (evidence / 'arm-ui-test.log').open('w') as log:
        subprocess.run([str(evidence / 'keyboard-delay-test'), str(evidence / 'arm-keyboard-report.json')],
                       env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=60)
    print(json.dumps({'prepared': True, 'qt_sha256': digest(release / 'build/final/phaseone-viewer'),
                      'source_backup': str(source_backup)}), flush=True)
elif sys.argv[1] == 'install':
    incoming = Path('/tmp/phaseone-delay-cli')
    expected = sys.argv[2]
    assert digest(incoming) == expected
    cli = base / 'bin/phaseone'
    qt = release / 'build/qt/phaseone-viewer'
    backups = {cli: cli.with_name('phaseone.before-rearm-delay-20261028'),
               qt: qt.with_name('phaseone-viewer.before-rearm-delay-20261028')}
    override = Path('/etc/systemd/system/phaseone-viewer.service.d/25-rearm-delay.conf')
    assert source_backup.exists() and not override.exists()
    assert all(not p.exists() for p in backups.values())
    assert json.loads((evidence / 'arm-keyboard-report.json').read_text())['passed']
    settings = base / 'wb-settings.ini'
    settings_before = digest(settings)
    subprocess.run(['systemctl', 'stop', 'phaseone-viewer.service'], check=True, timeout=30)
    try:
        for target, backup in backups.items():
            shutil.copy2(target, backup)
        replace(incoming, cli)
        replace(release / 'build/final/phaseone-viewer', qt)
        override.parent.mkdir(parents=True, exist_ok=True)
        override.write_text('[Service]\nEnvironment=PHASEONE_REARM_DELAY_MS=5000\n')
        record = {'utc': datetime.now(timezone.utc).isoformat(), 'cli_sha256': digest(cli),
                  'qt_sha256': digest(qt), 'rearm_delay_ms': 5000,
                  'delay_scope': 'after completed RAW and verified transfer cleanup, before next host RX/TS enable',
                  'backups': {str(k): str(v) for k, v in backups.items()},
                  'settings_sha256': settings_before, 'hardware_validation': 'pending physical exposures'}
        assert digest(settings) == settings_before
        (evidence / 'deployment.json').write_text(json.dumps(record, indent=2) + '\n')
        os.sync()
        subprocess.run(['systemctl', 'daemon-reload'], check=True)
        print(json.dumps(record), flush=True)
    except Exception:
        for target, backup in backups.items():
            if backup.exists():
                replace(backup, target)
        override.unlink(missing_ok=True)
        subprocess.run(['systemctl', 'daemon-reload'], check=True)
        raise
    finally:
        subprocess.run(['systemctl', 'start', 'phaseone-viewer.service'], check=True, timeout=30)
else:
    raise SystemExit('Expected prepare or install SHA256')
