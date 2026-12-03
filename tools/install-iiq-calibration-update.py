#!/usr/bin/env python3
"""Pi build/deployment and offline calibration-binding GPU checks (no camera)."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

base = Path('/root/phaseone-arm-20261024')
release = (base / 'current').resolve()
out = base / 'evidence/iiq-calibration-20261104'
backup = base / 'backups/iiq-calibration-20261104'
exe = release / 'build/qt/phaseone-viewer'
cli = base / 'bin/phaseone'


def run_log(command, name, timeout):
    with (out / name).open('w') as log:
        subprocess.run(command, cwd=release, env=dict(os.environ, CARGO_BUILD_JOBS='1'),
                       stdout=log, stderr=subprocess.STDOUT, timeout=timeout, check=True)


out.mkdir(parents=True, exist_ok=True)
backup.mkdir(parents=True, exist_ok=True)
for source in (exe, cli):
    target = backup / source.name
    if not target.exists():
        shutil.copy2(source, target)

subprocess.run(['systemctl', 'stop', 'phaseone-viewer.service'], check=True, timeout=30)
try:
    run_log(['cargo', 'build', '--release', '--locked'], 'rust-release.log', 1200)
    run_log(['cmake', '--build', 'build/qt', '--parallel', '1', '--target', 'phaseone-viewer'], 'qt-build.log', 1200)
    staged = cli.with_name('phaseone.iiq-staged')
    shutil.copy2(release / 'target/release/phaseone', staged)
    staged.chmod(0o755)
    with staged.open('rb') as f:
        os.fsync(f.fileno())
    os.replace(staged, cli)
    original_meta = base / 'evidence/h25-native-20261104/14793/meta.json'
    native = json.loads(original_meta.read_text())
    native['raw_file'] = str(original_meta.parent / 'sensor-u16le.bin')
    profile = base / 'calibration/CC001454.json'
    cases = [('identity-failed', False), ('identity-matched-fixture', True)]
    reports = []
    env = dict(os.environ, QT_QPA_PLATFORM='offscreen', PHASEONE_HEADLESS_EGL='1',
               EGL_PLATFORM='surfaceless', XDG_RUNTIME_DIR='/run/user/0',
               PHASEONE_CALIBRATION_DIR=str(base / 'calibration'))
    for name, available in cases:
        meta = dict(native, calibration_available=available, calibration_profile=str(profile),
                    calibration_status='available' if available else 'failed',
                    calibration_error=None if available else 'offline negative identity fixture',
                    calibration_source='offline-fixture-not-hardware')
        path = out / (name + '.meta.json')
        path.write_text(json.dumps(meta))
        options = {'wb_mode': 'shot', 'color_pipeline': 'c1-lightphase-v9', 'c1_profile': 'Outdoor Daylight'}
        result = subprocess.run([str(exe), '--render', str(path), '--output', str(out / (name + '.jpg')),
                                 '--render-options', json.dumps(options)], env=env, text=True,
                                capture_output=True, check=True, timeout=120)
        (out / (name + '.log')).write_text(result.stdout + result.stderr)
        report = json.loads(result.stdout)
        assert report['gpu'] and report['dimensions'] == [5455, 4096]
        assert report['factory_defects']['applied'] is available
        if available:
            assert report['factory_defects']['columns'] == 4 and report['factory_defects']['pixels'] == 4912
        else:
            assert report['factory_defects']['reason'] == 'current-camera-calibration-unavailable'
        reports.append({'case': name, 'gpu': report['gpu'], 'dimensions': report['dimensions'],
                        'factory_defects': report['factory_defects']})
    record = {'cli_sha256': hashlib.sha256(cli.read_bytes()).hexdigest(),
              'viewer_sha256': hashlib.sha256(exe.read_bytes()).hexdigest(), 'gpu_checks': reports,
              'physical_download_verified': False, 'capture_one_GUI_verified': False,
              'capture_one_IIQ_equivalence': False}
    (out / 'deployment.json').write_text(json.dumps(record, indent=2) + '\n')
    os.sync()
except BaseException:
    for target in (exe, cli):
        shutil.copy2(backup / target.name, target)
    raise
finally:
    subprocess.run(['systemctl', 'start', 'phaseone-viewer.service'], check=True, timeout=30)
print(json.dumps(record), flush=True)
