#!/usr/bin/env python3
"""Leave repaired R414 C7 camera power disabled for a back exchange.

Stop phaseone-ts1f first. This does not disable any external power source and
does not measure the voltage at the FireWire port.
"""
import fcntl
import json
from pathlib import Path
import time

lock = open('/run/phaseone-firewire-power-cycle.lock', 'w')
fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
compatible = Path('/proc/device-tree/compatible').read_bytes().split(b'\0')
if b'rockchip,rk3566' not in compatible or not any(b'tspi' in x for x in compatible):
    raise SystemExit('Expected the observed RK3566 TSPI board')
for task in Path('/proc').glob('[0-9]*/cmdline'):
    try:
        args = task.read_bytes().split(b'\0')
    except (OSError, ProcessLookupError):
        continue
    if args and Path(args[0].decode(errors='replace')).name.startswith('phaseone'):
        raise SystemExit('Stop the camera service and CLI before disabling 12V')
root = Path('/sys/class/gpio')
chips = [p for p in root.glob('gpiochip*') if (p/'label').read_text().strip() == 'gpio3']
if len(chips) != 1:
    raise SystemExit('Cannot resolve GPIO3 C7')
line = root/f'gpio{int((chips[0]/"base").read_text())+23}'
if not line.exists() or (line/'direction').read_text().strip() != 'out':
    raise SystemExit('C7 is not configured as output')
if (line/'active_low').read_text().strip() != '0':
    raise SystemExit('Unexpected C7 polarity')
(line/'value').write_text('0')
time.sleep(10)
if (line/'value').read_text().strip() != '0':
    raise SystemExit('12V disable request readback failed')
print(json.dumps({'event': 'firewire-12v-held-off', 'off_seconds': 10,
                  'devices': sorted(str(p) for p in Path('/dev').glob('fw*')),
                  'port_voltage_measured': False}), flush=True)
