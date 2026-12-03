#!/usr/bin/env python3
"""Run one isolated H25 native software-capture request; no driver/power changes.

Requires the original GUID driver and an inactive GUI. The CLI binds the live
identity/generation, opens normal RX, then attempts command4 once. This does not
operate a mechanical shutter or assert that CCD activation has succeeded.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import time


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--sha256', required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    assert os.geteuid() == 0
    assert sha(args.binary) == args.sha256
    assert sha('/lib/modules/6.1.141/extra/firewire-ohci.ko') == (
        'c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a')
    parameters = Path('/sys/module/firewire_ohci/parameters')
    assert not any((parameters / name).exists() for name in
                   ('scbf', 'ppb_audit', 'rx_snapshot', 'rx_payload_snapshot'))
    assert Path('/sys/class/gpio/gpio119/value').read_text().strip() == '1'
    assert subprocess.check_output(['systemctl', 'show', 'phaseone-ts1f.service',
        '-p', 'ActiveState', '--value'], text=True).strip() == 'inactive'
    for p in Path('/proc').glob('[0-9]*/cmdline'):
        try:
            argv = p.read_bytes().split(b'\0')
        except (FileNotFoundError, PermissionError, ProcessLookupError):
            continue
        assert not (argv and b'phaseone' in argv[0] and any(
            x in argv for x in (b'capture', b'capture-remote-once', b'listen')))
    args.output.mkdir(parents=True, exist_ok=False)
    env = {key: value for key, value in os.environ.items()
           if not key.startswith('PHASEONE_')}
    command = [str(args.binary), 'capture-remote-once', '--device', '/dev/fw1',
        '--iso', '50', '--output', str(args.output / 'frame'), '--timeout', '30',
        '--calibration-dir', '/userdata/phaseone/calibration']
    record = {'boot': Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
        'binary_sha256': args.sha256, 'argv': command,
        'started_monotonic': time.monotonic(), 'software_request_only': True,
        'ccd_activation_verified': False, 'retry': False, 'power_changed': False}

    def run_readonly(argv, name):
        result = subprocess.run(argv, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=20, env=env)
        (args.output / name).write_bytes(result.stdout)
        return result

    probe = run_readonly([str(args.binary), 'probe', '--device', '/dev/fw1'],
                         'probe-before.jsonl')
    assert probe.returncode == 0
    events = [json.loads(line) for line in probe.stdout.splitlines()]
    device = next(e for e in events if e.get('event') == 'probe')['devices'][0]
    assert device['serial'] == 'CC001454' and device['guid'] == '00e05800008405ae'
    assert device['model_id'] == 0x50 and device['supported']
    record['device'] = device
    assert run_readonly([str(args.binary), 'status', '--device', '/dev/fw1'],
                        'status-before.jsonl').returncode == 0
    run_readonly(['dmesg'], 'dmesg-before.log')
    (args.output / 'trial.json').write_text(json.dumps(record, indent=2) + '\n')
    with (args.output / 'capture.log').open('xb') as log:
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT,
                                   env=env, start_new_session=True)
        record['receiver_pid'] = process.pid
        (args.output / 'trial.json').write_text(json.dumps(record, indent=2) + '\n')
        try:
            record['exit_code'] = process.wait(timeout=80)
        except subprocess.TimeoutExpired:
            record['supervisor_timeout'] = True
            os.killpg(process.pid, signal.SIGTERM)
            try:
                record['exit_code'] = process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                record['exit_code'] = process.wait(timeout=5)
    record['finished_monotonic'] = time.monotonic()
    run_readonly([str(args.binary), 'status', '--device', '/dev/fw1'],
                 'status-after.jsonl')
    run_readonly(['dmesg'], 'dmesg-after.log')
    (args.output / 'trial.json').write_text(json.dumps(record, indent=2) + '\n')
    os.sync()
    print(json.dumps({key: record.get(key) for key in (
        'boot', 'receiver_pid', 'exit_code', 'supervisor_timeout',
        'started_monotonic', 'finished_monotonic')}), flush=True)


if __name__ == '__main__':
    main()
