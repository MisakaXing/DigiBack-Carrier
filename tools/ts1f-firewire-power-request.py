#!/usr/bin/env python3
"""Restore R414's C7 enable request without cycling an already powered back.

Interim sysfs control until the complete R414 power driver is integrated.
Does not drive C6/D4, interpret PG, claim actual voltage, or reset the camera.
"""
import json
from pathlib import Path

compatible = Path('/proc/device-tree/compatible').read_bytes().split(b'\0')
if b'rockchip,rk3566' not in compatible or not any(b'tspi' in x for x in compatible):
    raise SystemExit('Expected the observed RK3566 TSPI board')
pci = Path('/sys/bus/pci/devices/0000:01:00.0')
if (pci/'vendor').read_text().strip() != '0x1106' or (pci/'device').read_text().strip() != '0x3403':
    raise SystemExit('Expected R414 VT6315 endpoint')
root = Path('/sys/class/gpio')
chips = [p for p in root.glob('gpiochip*') if (p/'label').read_text().strip() == 'gpio3']
if len(chips) != 1 or int((chips[0]/'ngpio').read_text()) <= 23:
    raise SystemExit('Cannot resolve GPIO bank 3, offset 23')
number = int((chips[0]/'base').read_text()) + 23
line = root/f'gpio{number}'
if not line.exists():
    (root/'export').write_text(str(number))
# Writing "high" sets direction and initial value together, avoiding a low pulse.
# The sysfs export remains owned after this helper exits.
already_high = ((line/'direction').read_text().strip() == 'out'
                and (line/'value').read_text().strip() == '1')
if not already_high:
    (line/'direction').write_text('high')
if (line/'direction').read_text().strip() != 'out' or (line/'value').read_text().strip() != '1':
    raise SystemExit('C7 request did not read back high')
print(json.dumps({'event': 'r414_firewire_power_request', 'bank': 3, 'offset': 23,
                  'requested': True, 'already_high': already_high,
                  'actual_port_voltage_verified': False}))
