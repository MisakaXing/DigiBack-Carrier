#!/usr/bin/env python3
"""Controlled shared LCD/touch supply recovery for TS1F MD0550 diagnosis.

Uses the bound Goodix driver and RandR, never overrides regulator-owned GPIOs.
An enable-low observation is a software request check, not a voltage reading.
"""
import fcntl
import json
import os
from pathlib import Path
import re
import subprocess
import time


def run(*args):
    return subprocess.run(args, check=True, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=30).stdout


def snapshot(event):
    gpio = Path('/sys/kernel/debug/gpio').read_text()
    power = Path('/sys/kernel/debug/regulator/regulator_summary').read_text()
    lines = [line for line in gpio.splitlines() if re.search(r'gpio-(100|123)\s', line)]
    rows = power.splitlines()
    at = next((i for i, line in enumerate(rows) if 'ts1f-lcd-5v' in line), -1)
    print(json.dumps({'event': event, 'monotonic': time.monotonic(), 'gpio': lines,
                      'regulator': rows[at:at+9] if at >= 0 else [],
                      'port_voltage_measured': False}), flush=True)
    return gpio


def main():
    lock = open('/run/phaseone-panel-cold-recovery.lock', 'w')
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    compatible = Path('/proc/device-tree/compatible').read_bytes().split(b'\0')
    if b'rockchip,rk3566' not in compatible or not any(b'tspi' in v for v in compatible):
        raise RuntimeError('Expected TS1F board')
    dt = Path('/sys/firmware/devicetree/base/dsi@fe070000/panel@0')
    if (dt/'compatible').read_bytes() != b'simple-panel-dsi\0':
        raise RuntimeError('Unexpected panel driver')
    reset = (dt/'reset-gpios').read_bytes()
    if reset[-8:] != bytes.fromhex('0000001b00000001'):
        raise RuntimeError('Unexpected panel reset line')
    device = Path('/sys/bus/i2c/devices/1-005d')
    driver = (device/'driver').resolve(strict=True)
    if driver.name != 'Goodix-TS-ts1f' or (device/'name').read_text().strip() != 'gt911':
        raise RuntimeError('Unexpected bound touch driver')
    # This recovery does not alter the current display mode or panel DT.
    os.environ['DISPLAY'] = ':0'
    os.environ['XAUTHORITY'] = '/var/run/lightdm/root/:0'
    screen = run('xrandr', '--current')
    if not re.search(r'^DSI-1 connected(?: primary)? 1080x1920\+', screen, re.M):
        raise RuntimeError('Run this diagnostic from the native portrait baseline')
    active = subprocess.run(['systemctl', 'is-active', '--quiet', 'phaseone-ts1f']).returncode == 0
    if active:
        run('systemctl', 'stop', 'phaseone-ts1f')
    panel_off = False
    touch_detached = False
    restored = False
    try:
        snapshot('before-panel-recovery')
        run('xrandr', '--output', 'DSI-1', '--off')
        panel_off = True
        snapshot('dsi-off-touch-still-bound')
        (driver/'unbind').write_text(device.name)
        touch_detached = True
        gpio = snapshot('dsi-and-touch-disabled')
        if not re.search(r'gpio-100\s+\([^\n]*\) out lo\b', gpio):
            raise RuntimeError('Shared LCD 5V enable did not go low; cold reset not verified')
        time.sleep(10)
        run('xrandr', '--output', 'DSI-1', '--mode', '1080x1920', '--rotate', 'normal')
        panel_off = False
        time.sleep(1)
        (driver/'bind').write_text(device.name)
        touch_detached = False
        restored = True
        snapshot('panel-and-touch-restored')
    finally:
        # Recover display/touch even if an intermediate assertion or command fails.
        errors = []
        if panel_off:
            try:
                run('xrandr', '--output', 'DSI-1', '--mode', '1080x1920', '--rotate', 'normal')
            except Exception as error:
                errors.append('display restore: '+str(error))
        if touch_detached:
            try:
                (driver/'bind').write_text(device.name)
            except Exception as error:
                errors.append('touch restore: '+str(error))
        if active:
            try:
                run('systemctl', 'start', '--no-block', 'phaseone-ts1f')
            except Exception as error:
                errors.append('viewer restore: '+str(error))
        print(json.dumps({'event': 'panel-cold-recovery-finished', 'completed': restored,
                          'restore_errors': errors}), flush=True)
        if errors:
            raise RuntimeError('; '.join(errors))


if __name__ == '__main__':
    main()
