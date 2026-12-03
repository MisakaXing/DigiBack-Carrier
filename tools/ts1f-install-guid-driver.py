#!/usr/bin/env python3
"""Plan, install or roll back the exact TS1F VT6315 module already boot-tested.

Default is read-only. --apply changes the next boot only; never unloads or reboots.
Only install after capture verification and explicit approval of persistent setup.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--action', choices=['install', 'rollback'], default='install')
p.add_argument('--apply', action='store_true')
a = p.parse_args()
release = os.uname().release
if release != '6.1.141':
    raise SystemExit('This reviewed module is only for kernel 6.1.141')
pci = Path('/sys/bus/pci/devices/0000:01:00.0')
if (pci/'vendor').read_text().strip() != '0x1106' or (pci/'device').read_text().strip() != '0x3403':
    raise SystemExit('Expected the observed VT6315 PCI device')
base = Path('/userdata/phaseone')
original = base/'backups/guid/firewire-ohci.ko'
candidate = base/'driver-guid/firewire-ohci.ko'
target = Path('/lib/modules/6.1.141/extra/firewire-ohci.ko')
config = Path('/etc/modprobe.d/ts1f-vt6315-guid.conf')
expected_original = 'f6c5b5a68aa88603e4c1b0e13be71df3c564e9295c96db118b29afed33e1d0d0'
expected_candidate = 'c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a'
def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
if digest(original) != expected_original:
    raise SystemExit('Original backup hash mismatch')
if a.action == 'install' and digest(candidate) != expected_candidate:
    raise SystemExit('Boot-tested candidate hash mismatch')
if digest(target) not in (expected_original, expected_candidate):
    raise SystemExit('On-disk module was changed independently; refusing overwrite')
serial = Path('/proc/device-tree/serial-number').read_text().strip('\0\n')
if len(serial) != 16:
    raise SystemExit('Expected the board 64-bit serial number')
guid = (int(serial, 16) & 0xfcffffffffffffff) | 0x0200000000000000
running = Path('/sys/module/firewire_ohci/parameters/guid')
if a.action == 'install' and (not running.exists() or int(running.read_text().strip(), 0) != guid):
    raise SystemExit('Run and verify the approved GUID boot trial before installing')
config_text = f'# TS1F VT6315 without EEPROM; board-derived local GUID\noptions firewire_ohci guid=0x{guid:016x} debug=0\n'
if Path('/etc/modprobe.d/ts1f-guid-trial.conf').exists():
    raise SystemExit('One-boot trial configuration still present; wait for trial restore')
if config.exists() and config.read_text() != config_text:
    raise SystemExit('Unexpected existing GUID configuration; refusing overwrite')
plan = {'action': a.action, 'apply': a.apply, 'kernel': release,
        'guid': f'{guid:016x}', 'target': str(target), 'config': str(config),
        'current_disk_sha256': digest(target),
        'next_boot_sha256': expected_candidate if a.action == 'install' else expected_original,
        'original_backup': str(original), 'running_module_changed': False,
        'reboot_performed': False}
print(json.dumps(plan), flush=True)
if not a.apply:
    raise SystemExit(0)
if os.geteuid() != 0:
    raise SystemExit('--apply requires root')

def atomic_write(destination, data, mode=0o644):
    fd, name = tempfile.mkstemp(prefix='.phaseone-', dir=destination.parent)
    try:
        with os.fdopen(fd, 'wb') as out:
            out.write(data); out.flush(); os.fsync(out.fileno())
        os.chmod(name, mode)
        os.replace(name, destination)
    finally:
        Path(name).unlink(missing_ok=True)

# Disable only the one-boot trial's delayed disk restore; no hot module changes.
subprocess.run(['systemctl', 'stop', 'phaseone-guid-trial-rollback.service'], check=True)
subprocess.run(['systemctl', 'disable', 'phaseone-guid-trial-rollback.service'], check=True)
(base/'guid-trial.pending').unlink(missing_ok=True)
source = candidate if a.action == 'install' else original
atomic_write(target, source.read_bytes())
if a.action == 'install':
    atomic_write(config, config_text.encode())
else:
    config.unlink(missing_ok=True)
subprocess.run(['depmod', '-a', release], check=True)
plan['installed_disk_sha256'] = digest(target)
plan['completed_unix_ms'] = round(time.time()*1000)
atomic_write(base/'guid-driver-install.json', (json.dumps(plan, indent=2)+'\n').encode())
os.sync()
print(json.dumps({'completed': True, **plan}), flush=True)
