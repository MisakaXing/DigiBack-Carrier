#!/usr/bin/env python3
"""Install a tested capture CLI and enable bounded signal tracing on the ARM."""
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
release = (base/'current').resolve()
incoming = Path('/tmp/phaseone-near-trigger-cli')
expected = sys.argv[1]
assert hashlib.sha256(incoming.read_bytes()).hexdigest() == expected
target = base/'bin/phaseone'
backup = target.with_name('phaseone.before-listener-scope-20261028')
recorder = base/'tools/firewire_flight_recorder.py'
recorder_backup = recorder.with_name('firewire_flight_recorder.before-listener-scope-20261028.py')
override = Path('/etc/systemd/system/phaseone-viewer.service.d/20-capture-signal-trace.conf')
assert not backup.exists() and not recorder_backup.exists() and not override.exists()
source_backup = base/'source-before-listener-scope-20261028.tgz'
assert not source_backup.exists()
with tarfile.open('/tmp/phaseone-near-trigger-source.tgz') as archive:
    members = archive.getmembers()
    for m in members:
        p = Path(m.name)
        assert not p.is_absolute() and '..' not in p.parts
        assert p.parts[0] in ['src','native','tests','Cargo.toml','Cargo.lock','build.rs']
        assert m.isdir() or m.isfile()
    with tarfile.open(source_backup, 'w:gz') as saved:
        for name in ['src','native','tests','Cargo.toml','Cargo.lock','build.rs']:
            if (release/name).exists():
                saved.add(release/name, arcname=name)
    archive.extractall(release)

subprocess.run(['systemctl','stop','phaseone-viewer.service'], check=True, timeout=30)
try:
    shutil.copy2(target, backup)
    shutil.copy2(recorder, recorder_backup)
    new = target.with_name('phaseone.lifecycle-new')
    shutil.copy2(incoming, new)
    new.chmod(0o755)
    with new.open('rb') as f:
        os.fsync(f.fileno())
    os.replace(new, target)
    shutil.copy2('/tmp/phaseone-near-trigger-recorder.py', recorder)
    override.parent.mkdir(parents=True, exist_ok=True)
    override.write_text('[Service]\nEnvironment=PHASEONE_CAPTURE_TRACE_SIGNALS=1\n')
    record = dict(utc=datetime.now(timezone.utc).isoformat(), cli_sha256=expected,
                  cli_backup=str(backup), source_backup=str(source_backup),
                  image_settings_scope='listener lifetime',
                  frame_end_order='stop transfer + 100ms settle, stop RX, restore TS, then save RAW',
                  signal_trace='read-only CS60/IS08/IS0c every 500ms while waiting; log changes',
                  hardware_validation='pending one-second exposures approximately three seconds apart')
    (base/'evidence/near-trigger-deployment-20261028.json').write_text(json.dumps(record,indent=2)+'\n')
    os.sync()
    subprocess.run(['systemctl','daemon-reload'], check=True)
    subprocess.run(['systemctl','restart','phaseone-firewire-recorder.service'], check=True, timeout=15)
    print(json.dumps(record), flush=True)
except Exception:
    if backup.exists():
        new = target.with_name('phaseone.lifecycle-rollback')
        shutil.copy2(backup, new)
        os.replace(new, target)
    if recorder_backup.exists():
        shutil.copy2(recorder_backup, recorder)
    override.unlink(missing_ok=True)
    subprocess.run(['systemctl','daemon-reload'], check=True)
    subprocess.run(['systemctl','restart','phaseone-firewire-recorder.service'], check=True, timeout=15)
    raise
finally:
    subprocess.run(['systemctl','start','phaseone-viewer.service'], check=True, timeout=30)
