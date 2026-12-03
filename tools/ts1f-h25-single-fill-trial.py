#!/usr/bin/env python3
"""One H25 single-fill audit boot, hash-bound backup and disk rollback; never powers back on."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--arm', action='store_true')
p.add_argument('--restore-after-boot', action='store_true')
a = p.parse_args()
base = Path('/userdata/phaseone')
module = Path('/lib/modules/6.1.141/extra/firewire-ohci.ko')
candidate = base/'single-fill-kit-20261115/firewire-ohci.ko'
original_sha = 'c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a'
candidate_sha = '82ef9a50c4d662f6a43061653c5b9177f668f8972f5364fa18a841fea8c3e32f'
backup = base/'backups/h25-single-fill-20261115/firewire-ohci.ko'
state = base/'h25-single-fill-trial.pending.json'
config = Path('/etc/modprobe.d/zz-ts1f-h25-single-fill-trial.conf')
unit = Path('/etc/systemd/system/phaseone-h25-single-fill-rollback.service')
boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def atomic(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, name = tempfile.mkstemp(dir=path.parent, prefix='.h25-single-fill-')
    try:
        with os.fdopen(fd, 'wb') as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(name, 0o644)
        os.replace(name, path)
    finally:
        Path(name).unlink(missing_ok=True)
def restore():
    assert sha(backup) == original_sha
    assert sha(module) in (original_sha, candidate_sha)
    atomic(module, backup.read_bytes())
    config.unlink(missing_ok=True)
    subprocess.run(['depmod', '-a', '6.1.141'], check=True)
    if state.exists():
        state.rename(base/'h25-single-fill-trial.restored.json')
    os.sync()
    print('Original disk module restored; running audit remains until reboot; service stays disabled', flush=True)
if a.restore_after_boot:
    assert state.exists()
    assert json.loads(state.read_text())['boot'] != boot
    time.sleep(55)
    restore()
    raise SystemExit(0)
assert os.uname().release == '6.1.141'
assert sha(module) == original_sha and sha(candidate) == candidate_sha
assert Path('/sys/class/gpio/gpio119/value').read_text().strip() == '0'
assert sorted(str(p) for p in Path('/dev').glob('fw[0-9]*')) == ['/dev/fw0']
assert subprocess.check_output(['systemctl','show','phaseone-ts1f.service','-p','ActiveState','--value'],text=True).strip() == 'inactive'
for path in Path('/proc').glob('[0-9]*/cmdline'):
    try:
        argv = path.read_bytes().split(b'\0')
    except (FileNotFoundError, PermissionError, ProcessLookupError):
        continue
    assert not (argv and b'phaseone' in argv[0] and (b'capture' in argv or b'listen' in argv))
assert not state.exists() and not config.exists() and not unit.exists()
assert not list(base.glob('*trial.pending.json'))
enabled = subprocess.getoutput('systemctl is-enabled phaseone-ts1f.service').strip()
plan = dict(boot=boot, original_sha=original_sha, candidate_sha=candidate_sha,
            previous_service_enabled=enabled, service_remains_disabled_for_manual_test=True,
            disk_rollback_seconds=55, reboot=False, power_on=False)
print(json.dumps(plan), flush=True)
if not a.arm:
    raise SystemExit(0)
assert os.geteuid() == 0
assert not backup.exists() or sha(backup) == original_sha
atomic(backup, module.read_bytes())
try:
    atomic(state, (json.dumps(plan)+'\n').encode())
    atomic(unit, b'''[Unit]
Description=Restore original disk module after PPB audit boot
DefaultDependencies=no
After=local-fs.target
Before=systemd-modules-load.service
ConditionPathExists=/userdata/phaseone/h25-single-fill-trial.pending.json
[Service]
Type=simple
ExecStart=/usr/bin/python3 /userdata/phaseone/ts1f-h25-single-fill-trial.py --restore-after-boot
[Install]
WantedBy=sysinit.target
''')
    atomic(config, b'options firewire_ohci scbf=1 rx_snapshot=1\n')
    subprocess.run(['systemctl','disable','phaseone-ts1f.service'], check=True)
    subprocess.run(['systemctl','daemon-reload'], check=True)
    subprocess.run(['systemctl','enable',unit.name], check=True)
    atomic(module, candidate.read_bytes())
    subprocess.run(['depmod','-a','6.1.141'], check=True)
    os.sync()
except BaseException:
    restore()
    if enabled == 'enabled':
        subprocess.run(['systemctl','enable','phaseone-ts1f.service'], check=True)
    raise
print('Armed; no reboot, camera power-on or hot module change performed', flush=True)
