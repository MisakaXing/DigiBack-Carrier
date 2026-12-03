#!/usr/bin/env python3
"""Bounded read-only VT6315 register watcher; run on TS1F during a shot.

Only maps BAR0 for reading. No PHY commands, register writes or resets.
Changes sampled at 20 ms do not establish precise ordering of faster events.
"""
import argparse
import json
import mmap
import os
from pathlib import Path
import struct
import time

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--seconds', type=int, default=120)
p.add_argument('--output', type=Path, required=True)
a = p.parse_args()
if not 1 <= a.seconds <= 3600:
    p.error('--seconds must be in 1..3600')
base = Path('/sys/bus/pci/devices/0000:01:00.0')
if base.joinpath('vendor').read_text().strip() != '0x1106' or base.joinpath('device').read_text().strip() != '0x3403':
    raise SystemExit('Requires the observed VT6315 controller')
regs = {'hc':0x50, 'event':0x80, 'mask':0x88, 'ir_event':0xa0, 'ir_mask':0xa8,
        'link':0xe0, 'node':0xe8, 'at_req':0x180, 'at_cmd':0x18c,
        'ar_req':0x1c0, 'ar_resp':0x1e0, 'ir0':0x400, 'ir_cmd':0x40c, 'ir_match':0x410}
fd = os.open(base / 'resource0', os.O_RDONLY)
with mmap.mmap(fd, 2048, prot=mmap.PROT_READ) as mm, a.output.open('x') as out:
    before = None
    start = time.monotonic()
    while time.monotonic() - start < a.seconds:
        state = {k:struct.unpack_from('<I', mm, v)[0] for k,v in regs.items()}
        if state != before:
            out.write(json.dumps({'monotonic_ms':round(time.monotonic()*1000),
                                  'unix_ms':round(time.time()*1000),
                                  'registers':{k:hex(v) for k,v in state.items()}})+'\n')
            out.flush()
            before = state
            if out.tell() >= 16 * 1024 * 1024:
                break  # Bound passive evidence storage as well as recording time.
        time.sleep(.02)
os.close(fd)
