#!/usr/bin/env python3
"""Explicit R414 C7 12V recovery, authorized for the repaired port hardware.

Call after stopping capture. Never drives the C6/D4 status pins or reloads the
FireWire kernel driver. Always restores the enable request on exit.
"""
import fcntl
import json
from pathlib import Path
import time


def main():
    lock = open('/run/phaseone-firewire-power-cycle.lock', 'w')
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    compatible = Path('/proc/device-tree/compatible').read_bytes().split(b'\0')
    if b'rockchip,rk3566' not in compatible or not any(b'tspi' in v for v in compatible):
        raise RuntimeError('Expected R414 TS1F board')
    for task in Path('/proc').glob('[0-9]*/cmdline'):
        try:
            args = task.read_bytes().split(b'\0')
        except (OSError, ProcessLookupError):
            continue
        if args and Path(args[0].decode(errors='replace')).name.startswith('phaseone') and len(args) > 1:
            if args[1] in (b'listen', b'capture', b'recover', b'probe', b'fetch-calibration'):
                raise RuntimeError('Stop the active camera CLI before cycling 12V')
    root = Path('/sys/class/gpio')
    chips = [p for p in root.glob('gpiochip*') if (p/'label').read_text().strip() == 'gpio3']
    if len(chips) != 1:
        raise RuntimeError('Cannot resolve GPIO3 C7')
    line = root/f'gpio{int((chips[0]/"base").read_text())+23}'
    if not line.exists() or (line/'direction').read_text().strip() != 'out':
        raise RuntimeError('C7 power-enable request is not configured as output')
    if (line/'active_low').read_text().strip() != '0':
        raise RuntimeError('Unexpected C7 polarity')
    before = sorted(str(p) for p in Path('/dev').glob('fw*'))
    try:
        (line/'value').write_text('0')
        if (line/'value').read_text().strip() != '0':
            raise RuntimeError('12V disable request readback failed')
        print(json.dumps({'event': 'firewire-12v-off', 'devices_before': before}), flush=True)
        time.sleep(10)
        print(json.dumps({'event': 'firewire-12v-off-wait-complete',
                          'devices': sorted(str(p) for p in Path('/dev').glob('fw*'))}), flush=True)
    finally:
        (line/'value').write_text('1')
    if (line/'value').read_text().strip() != '1':
        raise RuntimeError('12V enable request readback failed')
    time.sleep(3)
    print(json.dumps({'event': 'firewire-12v-on', 'off_seconds': 10,
                      'devices': sorted(str(p) for p in Path('/dev').glob('fw*')),
                      'port_voltage_measured': False}), flush=True)


if __name__ == '__main__':
    main()
