#!/usr/bin/env python3
"""Complete a public RAW download with bounded HTTP ranges and a supplied SHA256."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import re
import subprocess

p = argparse.ArgumentParser()
p.add_argument('--url', required=True)
p.add_argument('--output', required=True)
p.add_argument('--size', required=True, type=int)
p.add_argument('--sha256', required=True)
a = p.parse_args()
out = Path(a.output)
partial = out.with_name(out.name + '.part')
start = partial.stat().st_size if partial.exists() else 0
assert 0 <= start <= a.size
chunk = max(1, (a.size - start + 3) // 4)
ranges = [(n, min(a.size - 1, n + chunk - 1)) for n in range(start, a.size, chunk)]

def download(pair):
    lo, hi = pair
    part = out.with_name(out.name + f'.range-{lo}-{hi}')
    if not part.exists() or part.stat().st_size != hi - lo + 1:
        header = part.with_name(part.name + '.headers')
        subprocess.run(['curl', '-fsS', '--max-time', '600', '--retry', '1',
                        '--range', f'{lo}-{hi}', '--dump-header', str(header),
                        a.url, '-o', str(part)], check=True)
        headers = header.read_text().lower()
        assert re.search(rf'content-range:\s*bytes {lo}-{hi}/{a.size}\s', headers), headers
    assert part.stat().st_size == hi - lo + 1
    print(f'Range complete: {lo}-{hi}', flush=True)
    return part

with ThreadPoolExecutor(max_workers=4) as pool:
    parts = list(pool.map(download, ranges))
with partial.open('ab') as f:
    for part in parts:
        with part.open('rb') as source:
            while data := source.read(1024 * 1024):
                f.write(data)
assert partial.stat().st_size == a.size
digest = hashlib.file_digest(partial.open('rb'), 'sha256').hexdigest()
assert digest == a.sha256, (digest, a.sha256)
partial.replace(out)
for part in parts:
    part.unlink()
    part.with_name(part.name + '.headers').unlink(missing_ok=True)
print(f'Verified {out}: {digest}', flush=True)
