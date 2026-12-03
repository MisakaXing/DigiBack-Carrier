#!/usr/bin/env python3
"""Trace the original driver's local-only H25-sized RX setup, with camera off.

Uses a new tracefs instance; does not replace a module or change global tracer
settings. Empty RX tests mapping/queue/unmap paths, not received pixel validity.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time


def main():
    trace_root = Path('/sys/kernel/tracing')
    instance = trace_root / 'instances/phaseone-host-dma-20261115'
    output = Path('/userdata/phaseone/tests/kernel-driver-audit-20261115/host-dma-trace')
    binary = Path('/userdata/phaseone/ppb-host-empty')
    assert os.geteuid() == 0
    assert Path('/sys/class/gpio/gpio119/value').read_text().strip() == '0'
    assert sorted(str(p) for p in Path('/dev').glob('fw[0-9]*')) == ['/dev/fw0']
    assert subprocess.getoutput('systemctl is-active phaseone-ts1f.service') == 'inactive'
    assert not instance.exists() and not output.exists()
    root_state = {name: (trace_root / name).read_text().strip()
                  for name in ('current_tracer', 'tracing_on')}
    names = ('dma_map_page_attrs', 'dma_unmap_page_attrs',
             'dma_sync_single_for_cpu', 'dma_sync_single_for_device',
             'arch_sync_dma_for_cpu', 'arch_sync_dma_for_device',
             'dma_direct_alloc', 'dma_alloc_from_pool',
             'fw_iso_buffer_map_dma', 'fw_iso_buffer_destroy')
    available = {line.split()[0] for line in
                 (trace_root / 'available_filter_functions').read_text().splitlines()}
    assert all(name in available for name in names)
    output.mkdir()
    instance.mkdir()
    child = None
    try:
        (instance / 'tracing_on').write_text('0')
        (instance / 'buffer_size_kb').write_text('16384')
        (instance / 'set_ftrace_filter').write_text('\n'.join(names) + '\n')
        (instance / 'current_tracer').write_text('function')
        # Hold the child on stdin until the PID filter is installed. exec keeps
        # its PID; pin to one CPU so this trace does not depend on migration.
        code = ('import os; os.sched_setaffinity(0,{1}); os.read(0,1); '
                'os.execl(' + repr(str(binary)) + ',' + repr(str(binary)) + ')')
        with (output / 'host-empty.log').open('xb') as log:
            child = subprocess.Popen(['python3', '-c', code], stdin=subprocess.PIPE,
                                     stdout=log, stderr=subprocess.STDOUT)
            (instance / 'set_ftrace_pid').write_text(str(child.pid))
            (instance / 'tracing_on').write_text('1')
            started = time.monotonic()
            child.stdin.write(b'1')
            child.stdin.close()
            code = child.wait(timeout=35)
            finished = time.monotonic()
        (instance / 'tracing_on').write_text('0')
        trace = (instance / 'trace').read_text()
        (output / 'trace.txt').write_text(trace)
        stats = {p.parent.name: p.read_text() for p in
                 (instance / 'per_cpu').glob('cpu*/stats')}
        counts = {name: sum((name + ' <-') in line for line in trace.splitlines())
                  for name in names}
        record = {'boot': Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
                  'pid': child.pid, 'exit_code': code,
                  'started_monotonic': started, 'finished_monotonic': finished,
                  'binary_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
                  'function_counts': counts, 'per_cpu_stats': stats,
                  'camera_power_requested': False, 'camera_frame_test': False,
                  'meaning': 'mapping, queue and unmap only; no ISO payload arrived'}
        (output / 'result.json').write_text(json.dumps(record, indent=2) + '\n')
        assert code == 0, (output / 'host-empty.log').read_text()
        print(json.dumps(record), flush=True)
    finally:
        if child is not None and child.poll() is None:
            child.kill()
            child.wait(timeout=5)
        (instance / 'tracing_on').write_text('0')
        (instance / 'current_tracer').write_text('nop')
        instance.rmdir()
        assert root_state == {name: (trace_root / name).read_text().strip()
                              for name in root_state}


if __name__ == '__main__':
    main()
