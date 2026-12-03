#!/usr/bin/env python3
"""Record panel lifecycle and power requests without changing display hardware.

Uses a private ftrace instance, filtered to panel/backlight functions and writes
to LCD power/reset GPIOs. Stops tracing and saves evidence on normal shutdown.
"""
import argparse
import json
import os
from pathlib import Path
import signal
import socket
import time


FUNCTIONS = (
    'pwm_backlight_update_status', 'drm_panel_prepare', 'drm_panel_unprepare',
    'drm_panel_enable', 'drm_panel_disable', 'panel_simple_enable',
    'panel_simple_disable', 'panel_simple_unprepare', 'panel_simple_prepare',
)


def read(path):
    try:
        return Path(path).read_text().strip()
    except OSError as error:
        return {'unavailable': str(error)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--duration', type=float, default=900)
    parser.add_argument('--output', type=Path, default=Path('/userdata/phaseone/display-diagnostics'))
    args = parser.parse_args()
    if not 1 <= args.duration <= 3600:
        parser.error('duration must be between 1 and 3600 seconds')
    compatible = Path('/proc/device-tree/compatible').read_bytes().split(b'\0')
    if b'rockchip,rk3566' not in compatible or not any(b'tspi' in v for v in compatible):
        raise RuntimeError('Expected TS1F board')
    root = Path('/sys/kernel/tracing')
    if not (root/'available_filter_functions').exists():
        root = Path('/sys/kernel/debug/tracing')
    trace = root/'instances/phaseone_display'
    trace.mkdir(exist_ok=True)
    if (trace/'current_tracer').read_text().strip() != 'nop':
        raise RuntimeError('Display observer instance already in use')
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    output = args.output/boot
    output.mkdir(parents=True, exist_ok=True)
    available = {line.split()[0] for line in (root/'available_filter_functions').read_text().splitlines()}
    functions = [name for name in FUNCTIONS if name in available]
    if not functions:
        raise RuntimeError('Panel functions unavailable for tracing')
    (trace/'tracing_on').write_text('0')
    (trace/'buffer_size_kb').write_text('128')
    (trace/'set_ftrace_filter').write_text('\n'.join(functions)+'\n')
    (trace/'trace').write_text('')
    gpio = trace/'events/gpio/gpio_value'
    gpio_enabled = False
    stop = False

    def terminate(*_):
        nonlocal stop
        stop = True

    signal.signal(signal.SIGTERM, terminate)
    signal.signal(signal.SIGINT, terminate)
    started = time.monotonic()
    try:
        if (gpio/'filter').exists():
            (gpio/'filter').write_text('(gpio == 100 || gpio == 123) && get == 0')
            (gpio/'enable').write_text('1')
            gpio_enabled = True
        (trace/'current_tracer').write_text('function')
        (trace/'tracing_on').write_text('1')
        (trace/'trace_marker').write_text('DISPLAY_OBSERVER_STARTED')
        with (output/'samples.jsonl').open('a', buffering=1) as log:
            log.write(json.dumps({'event': 'start', 'boot_id': boot, 'monotonic': started,
                                  'functions': functions, 'gpio_writes': gpio_enabled})+'\n')
            address = os.environ.get('NOTIFY_SOCKET')
            if address:
                with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as notify:
                    notify.connect('\0'+address[1:] if address.startswith('@') else address)
                    notify.sendall(b'READY=1')
            while not stop and time.monotonic()-started < args.duration:
                sample = {'event': 'sample', 'monotonic': time.monotonic()}
                for name in ('brightness', 'actual_brightness', 'bl_power'):
                    sample[name] = read('/sys/class/backlight/ts1f-backlight/'+name)
                sample['dsi_runtime'] = read('/sys/bus/platform/devices/fe070000.dsi/power/runtime_status')
                sample['drm_summary'] = read('/sys/kernel/debug/dri/0/summary')
                log.write(json.dumps(sample)+'\n')
                (output/'panel-trace.txt').write_text((trace/'trace').read_text())
                for _ in range(10):
                    if stop:
                        break
                    time.sleep(.5)
    finally:
        (trace/'tracing_on').write_text('0')
        (output/'panel-trace.txt').write_text((trace/'trace').read_text())
        (trace/'current_tracer').write_text('nop')
        if gpio_enabled:
            (gpio/'enable').write_text('0')
        (output/'result.json').write_text(json.dumps({'boot_id': boot,
            'elapsed_seconds': time.monotonic()-started, 'stopped_by_signal': stop})+'\n')
    print(json.dumps({'event': 'display-observer-saved', 'output': str(output)}))


if __name__ == '__main__':
    main()
