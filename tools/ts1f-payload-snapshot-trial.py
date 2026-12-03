#!/usr/bin/env python3
"""Read-only by default. Prepare one private payload-snapshot diagnostic boot. --plan is read-only; --arm changes the next boot only."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
group = parser.add_mutually_exclusive_group()
group.add_argument('--plan', action='store_true', help='Read-only plan (also the default)')
group.add_argument('--arm', action='store_true')
group.add_argument('--restore-after-boot', action='store_true')
args = parser.parse_args()
base = Path('/userdata/phaseone')
module = Path('/lib/modules/6.1.141/extra/firewire-ohci.ko')
candidate = base/'driver-payload-snapshot/firewire-ohci.ko'
backup = base/'backups/payload-snapshot/firewire-ohci.ko'
state = base/'payload-snapshot-trial.pending.json'
config = Path('/etc/modprobe.d/zz-ts1f-payload-snapshot-trial.conf')
pause = Path('/etc/systemd/system/phaseone-ts1f.service.d/91-payload-snapshot-trial-paused.conf')
unit = Path('/etc/systemd/system/phaseone-payload-snapshot-rollback.service')
expected_original = 'c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a'
expected_candidate = '0ddec9f576e42255c8fc5ed12c3fe038609f73a48772acc90662de5c253485d8'
boot_id = Path('/proc/sys/kernel/random/boot_id').read_text().strip()

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def atomic(p, data):
    p.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix='.payload-snapshot-', dir=p.parent)
    try:
        with os.fdopen(fd, 'wb') as f:
            f.write(data); f.flush(); os.fsync(f.fileno())
        os.chmod(temporary, 0o644)
        os.replace(temporary, p)
    finally:
        Path(temporary).unlink(missing_ok=True)

def restore():
    assert sha(backup) == expected_original, 'Rollback backup mismatch'
    assert sha(module) in (expected_original, expected_candidate), 'Independent disk module change'
    atomic(module, backup.read_bytes())
    # Preserve the approved paused state even if the display service starts
    # late or restarts after the persistent trial drop-in is removed.
    atomic(Path('/run/systemd/system/phaseone-ts1f.service.d/90-diagnostic-paused.conf'),
           b'[Service]\nExecStart=\nExecStart=/userdata/phaseone/build/phaseone-viewer --fullscreen --paused\n')
    config.unlink(missing_ok=True)
    pause.unlink(missing_ok=True)
    subprocess.run(['depmod', '-a', '6.1.141'], check=True)
    subprocess.run(['systemctl', 'daemon-reload'], check=True)
    if state.exists():
        state.rename(base/'payload-snapshot-trial.restored.json')
    os.sync()
    print('Restored GUID disk module; running module and paused GUI untouched', flush=True)

if args.restore_after_boot:
    if not state.exists():
        raise SystemExit('No pending trial')
    pending = json.loads(state.read_text())
    assert pending['armed_boot_id'] != boot_id, 'Do not restore in the arming boot'
    # Type=simple considers the process started before this delay. Module loading
    # proceeds while the helper waits; no hot replacement occurs after the wait.
    time.sleep(55)
    restore()
    raise SystemExit(0)

assert os.uname().release == '6.1.141'
pci = Path('/sys/bus/pci/devices/0000:01:00.0')
assert (pci/'vendor').read_text().strip() == '0x1106'
assert (pci/'device').read_text().strip() == '0x3403'
assert sha(module) == expected_original, 'Production GUID module mismatch'
assert sha(candidate) == expected_candidate, 'Reviewed diagnostic module mismatch'
assert not state.exists(), 'Another trial is pending'
assert not (base/'rx-snapshot-trial.pending.json').exists(), 'RX snapshot boot trial is still pending'
assert not (base/'guid-trial.pending.json').exists(), 'GUID boot trial is still pending'
assert not config.exists() and not pause.exists(), 'Trial configuration already exists'
assert not (base/'single-fill-trial.pending.json').exists(), 'Earlier trial pending'
assert Path('/sys/class/gpio/gpio119/value').read_text().strip() == '0', 'Keep C7 off'
assert sorted(str(p) for p in Path('/dev').glob('fw[0-9]*')) == ['/dev/fw0'], 'Host-only boot required'
assert Path('/etc/systemd/system/phaseone-ts1f.service.d/99-single-fill-host-only.conf').exists(), 'Power-on startup gate missing'
assert not unit.exists(), 'Rollback unit already exists; review before reusing'
assert not backup.exists() or sha(backup) == expected_original
assert not Path('/sys/module/firewire_ohci/parameters/rx_payload_snapshot').exists(), 'Candidate is already running'
plan = dict(action='arm' if args.arm else 'plan', module=str(module), candidate=str(candidate),
            backup=str(backup), current_sha256=expected_original,
            next_boot_sha256=expected_candidate, armed_boot_id=boot_id,
            config=str(config), paused_unit=str(pause), rollback_unit=str(unit),
            rollback_after_boot_seconds=55, running_module_changed=False,
            reboot_performed=False, rollback_guaranteed_if_boot_fails=False)
print(json.dumps(plan), flush=True)
if not args.arm:
    raise SystemExit(0)
assert os.geteuid() == 0
exec_start = subprocess.check_output(['systemctl', 'show', 'phaseone-ts1f.service',
                                      '-p', 'ExecStart', '--value'], text=True)
assert subprocess.run(['systemctl','is-active','--quiet','phaseone-ts1f.service']).returncode == 3, 'GUI must be inactive'
for process in Path('/proc').glob('[0-9]*/cmdline'):
    try:
        argv = process.read_bytes().split(b'\0')
    except (FileNotFoundError, PermissionError):
        continue
    assert not (argv and b'phaseone' in argv[0] and b'listen' in argv), 'Receiver process still running'
assert '--paused' in exec_start, 'Pause reception before arming the boot trial'
receiver = subprocess.run(['pgrep', '-f', r'/userdata/phaseone/bin/phaseone[^ ]* listen'],
                          stdout=subprocess.DEVNULL)
assert receiver.returncode == 1, 'Receiver running or process check failed'
if not backup.exists():
    atomic(backup, module.read_bytes())
try:
    atomic(state, (json.dumps(plan)+'\n').encode())
    atomic(unit, b'''[Unit]
Description=Restore GUID disk module after one private payload-snapshot diagnostic boot
DefaultDependencies=no
After=local-fs.target
Before=systemd-modules-load.service
ConditionPathExists=/userdata/phaseone/payload-snapshot-trial.pending.json
[Service]
Type=simple
ExecStart=/usr/bin/python3 /userdata/phaseone/ts1f-payload-snapshot-trial.py --restore-after-boot
[Install]
WantedBy=sysinit.target
''')
    atomic(config, b'options firewire_ohci scbf=1 rx_snapshot=1 rx_payload_snapshot=1\n')
    atomic(pause, b'[Service]\nExecStart=\nExecStart=/userdata/phaseone/build/phaseone-viewer --fullscreen --paused\n')
    subprocess.run(['systemctl', 'daemon-reload'], check=True)
    subprocess.run(['systemctl', 'enable', unit.name], check=True)
    atomic(module, candidate.read_bytes())
    subprocess.run(['depmod', '-a', '6.1.141'], check=True)
    os.sync()
except BaseException:
    restore()
    raise
print('Next boot armed; no reboot or hot driver operation performed', flush=True)
