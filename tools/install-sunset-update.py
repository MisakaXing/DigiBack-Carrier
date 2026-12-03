#!/usr/bin/env python3
"""Install the reviewed Qt update on the dedicated ARM, keeping rollback files."""
from pathlib import Path
from datetime import datetime, timezone
import hashlib
import json
import os
import shutil
import subprocess

base = Path('/root/phaseone-arm-20261024')
release = (base / 'current').resolve()
source = release / 'build/final/phaseone-viewer'
target = release / 'build/qt/phaseone-viewer'
backup = target.with_name('phaseone-viewer.before-sunset-20261028')
settings = base / 'wb-settings.ini'
settings_backup = base / 'wb-settings.before-sunset-20261028.ini'
assert source.is_file() and source.stat().st_size > 1000000
assert target.is_file() and settings.is_file()
assert not backup.exists() and not settings_backup.exists()
options = dict(color_pipeline='c1-lightphase-v9', c1_profile='Outdoor Daylight',
               wb_mode='auto', wb_method='grayness-index', wb_auto_strength=1,
               wb_temperature=5500, wb_tint=0, wb_temperature_bias=0)
# QSettings INI: quoted string containing compact JSON with escaped quotes.
setting_text = '[render]\noptions=' + json.dumps(json.dumps(options, separators=(',', ':'))) + '\n'
subprocess.run(['systemctl', 'stop', 'phaseone-viewer.service'], check=True, timeout=30)
try:
    shutil.copy2(target, backup)
    shutil.copy2(settings, settings_backup)
    new = target.with_name('phaseone-viewer.sunset-new')
    shutil.copy2(source, new)
    with new.open('rb') as f:
        os.fsync(f.fileno())
    os.replace(new, target)
    settings.write_text(setting_text)
    record = dict(utc=datetime.now(timezone.utc).isoformat(), installed_binary=str(target),
                  sha256=hashlib.sha256(target.read_bytes()).hexdigest(), backup=str(backup),
                  settings_backup=str(settings_backup), options=options,
                  camera_capture_cli_sha256=hashlib.sha256((base/'bin/phaseone').read_bytes()).hexdigest())
    (base/'evidence/sunset-deployment-20261028.json').write_text(json.dumps(record, indent=2)+'\n')
    os.sync()
    print(json.dumps(record), flush=True)
except Exception:
    if backup.exists():
        new = target.with_name('phaseone-viewer.rollback')
        shutil.copy2(backup, new)
        os.replace(new, target)
    if settings_backup.exists():
        shutil.copy2(settings_backup, settings)
    os.sync()
    raise
finally:
    subprocess.run(['systemctl', 'start', 'phaseone-viewer.service'], check=True, timeout=30)
