#!/usr/bin/env python3
"""One explicit H25 software-readout trial, recording its live mmap PFNs.

No module/power changes. PFNs are captured when the armed event is observed;
the actual descriptor addresses must be compared separately after STOP.
"""
import hashlib
import json
import os
from pathlib import Path
import select
import signal
import struct
import subprocess
import time


def page_map(pid, output):
    maps = Path(f'/proc/{pid}/maps').read_text()
    (output / 'receiver-maps.txt').write_text(maps)
    entries = [line for line in maps.splitlines()
               if line.split()[-1] == '/dev/fw1' and line.split()[1] == 'rw-s']
    assert len(entries) == 1, entries
    start, end = [int(x, 16) for x in entries[0].split()[0].split('-')]
    page_size = os.sysconf('SC_PAGESIZE')
    assert page_size == 4096 and end - start == 11345 * 4096
    with Path(f'/proc/{pid}/pagemap').open('rb') as file:
        file.seek((start // page_size) * 8)
        raw = file.read((end - start) // page_size * 8)
    (output / 'receiver-pagemap.u64le.bin').write_bytes(raw)
    values = [v[0] for v in struct.iter_unpack('<Q', raw)]
    present = [bool(v >> 63) for v in values]
    pfns = [v & ((1 << 55) - 1) for v in values]
    samples = {str(slot): {'pagemap_entry_hex': f'{values[slot]:016x}',
                          'present': present[slot],
                          'cpu_physical': pfns[slot] * page_size}
               for slot in (0, 1, 127, 4095, 8191, 11088)}
    return {'pid': pid, 'observed_monotonic': time.monotonic(),
            'vma_line': entries[0], 'page_size': page_size,
            'page_count': len(values), 'present_count': sum(present),
            'unique_pfn_count': len(set(pfns)), 'zero_pfn_count': pfns.count(0),
            'samples': samples,
            'scope': 'CPU PFNs while this mapping exists; not device DMA addresses or proof of payload content'}


def main():
    root = Path('/userdata/phaseone/tests/kernel-driver-audit-20261115/role-trial')
    output = root / 'software-map-2'
    binary = Path('/userdata/phaseone/tests/c1-remote-once-20261115/phaseone.remote-once')
    assert hashlib.sha256(binary.read_bytes()).hexdigest() == (
        '9b23d0c6af0c9972ea408ab9c08cab6c6af77c351b0f2165d1dbe57dcc584b80')
    assert Path('/sys/module/firewire_ohci/parameters/ppb_role_audit').read_text().strip() == 'Y'
    assert Path('/sys/module/firewire_ohci/notes/.note.gnu.build-id').read_bytes().hex().endswith(
        '3b5d709e26ad56c740b61e066b855d226e8d36c6')
    assert Path('/sys/class/gpio/gpio119/value').read_text().strip() == '1'
    assert subprocess.getoutput('systemctl is-active phaseone-ts1f.service') == 'inactive'
    output.mkdir(exist_ok=False)
    command = [str(binary), 'capture-remote-once', '--device', '/dev/fw1',
               '--iso', '50', '--output', str(output / 'frame'), '--timeout', '30',
               '--calibration-dir', '/userdata/phaseone/calibration']
    record = {'boot': Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
              'argv': command, 'started_monotonic': time.monotonic(),
              'external_shutter_requested': False, 'ccd_activation_verified': False}
    env = {k: v for k, v in os.environ.items() if not k.startswith('PHASEONE_')}
    child = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             stdin=subprocess.DEVNULL, env=env, start_new_session=True)
    record['pid'] = child.pid
    os.set_blocking(child.stdout.fileno(), False)
    pending = b''
    sampled = False
    deadline = time.monotonic() + 75
    try:
        with (output / 'capture.log').open('xb') as log:
            while True:
                if time.monotonic() >= deadline:
                    raise TimeoutError('bounded capture supervisor expired')
                if not select.select([child.stdout], [], [], 1)[0]:
                    continue
                chunk = os.read(child.stdout.fileno(), 65536)
                if not chunk:
                    break
                log.write(chunk)
                log.flush()
                pending += chunk
                while b'\n' in pending:
                    line, pending = pending.split(b'\n', 1)
                    try:
                        event = json.loads(line)
                    except ValueError:
                        continue
                    if event.get('event') == 'armed' and not sampled:
                        mapping = page_map(child.pid, output)
                        mapping['armed_event'] = event
                        (output / 'page-map.json').write_text(json.dumps(mapping, indent=2) + '\n')
                        sampled = True
        record['exit_code'] = child.wait(timeout=10)
    finally:
        if child.poll() is None:
            os.killpg(child.pid, signal.SIGTERM)
            try:
                child.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(child.pid, signal.SIGKILL)
                child.wait(timeout=5)
        record['finished_monotonic'] = time.monotonic()
        record['page_map_sampled'] = sampled
        (output / 'trial.json').write_text(json.dumps(record, indent=2) + '\n')
        (output / 'dmesg-after.log').write_text(subprocess.check_output(['dmesg'], text=True))
    print(json.dumps(record), flush=True)


if __name__ == '__main__':
    main()
