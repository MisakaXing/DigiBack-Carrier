#!/usr/bin/env python3
"""Compare STOP-synchronized kernel page fingerprints to saved, undecoded packets."""
import argparse
import hashlib
import json
from pathlib import Path
import re

def fnv(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return value

def compare(wire_path, kernel_path, since):
    pages, statuses, summaries = [], [], []
    for line in kernel_path.read_text(errors='replace').splitlines():
        t = re.match(r'\[\s*([0-9.]+)\]', line)
        if not t or float(t[1]) < since:
            continue
        if 'PPBAUDIT ' in line:
            summaries.append(line)
        elif 'PPBSTATUS ' in line:
            statuses.append(line)
        elif 'PPBPAGE ' in line:
            fields = dict(re.findall(r'(slot|bytes|zeros|a5|fnv|prefix)=([0-9a-f]+)', line))
            slot = int(fields['slot'])
            with wire_path.open('rb') as f:
                f.seek(slot * 4096)
                data = f.read(4096)
            observed = dict(bytes=len(data), zeros=data.count(0), a5=data.count(0xa5),
                            fnv=f'{fnv(data):08x}', prefix=data[:64].hex())
            expected = {k: int(fields[k]) if k in ('bytes','zeros','a5') else fields[k]
                        for k in observed}
            pages.append(dict(slot=slot, kernel=expected, saved=observed,
                              fingerprints_match=expected == observed))
    nonzero = 0
    bad_headers = []
    packets = 0
    digest = hashlib.sha256()
    with wire_path.open('rb') as f:
        while True:
            data = f.read(4096)
            if not data:
                break
            digest.update(data)
            packets += 1
            if len(data) != 4096 or int.from_bytes(data[:4], 'big') != 0x40000000 + packets:
                if len(bad_headers) < 16:
                    bad_headers.append(dict(packet=packets, bytes=len(data), header=data[:4].hex()))
            nonzero += len(data[4:]) - data[4:].count(0)
    return dict(wire=str(wire_path), wire_sha256=digest.hexdigest(), packets=packets,
                nonzero_bytes_after_private_headers=nonzero, bad_header_examples=bad_headers,
                kernel_summaries=summaries, descriptor_status_lines=statuses, pages=pages,
                all_six_fingerprints_match=len(pages)==6 and all(p['fingerprints_match'] for p in pages),
                scope='H25 4096-byte unfiltered image packets only; mismatch can also mean wrong session/slot mapping.',
                limitations=['FNV/count/prefix agreement is sampled fingerprint agreement, not full-byte equivalence.',
                             'This does not independently observe physical-wire payload or certify source-side CCD operation.',
                             'Event0 in the descriptor histogram is not automatically an error.'])

if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--wire', type=Path, required=True)
    p.add_argument('--kernel', type=Path, required=True)
    p.add_argument('--since', type=float, required=True)
    p.add_argument('--output', type=Path, required=True)
    a = p.parse_args()
    a.output.write_text(json.dumps(compare(a.wire, a.kernel, a.since), indent=2)+'\n')
