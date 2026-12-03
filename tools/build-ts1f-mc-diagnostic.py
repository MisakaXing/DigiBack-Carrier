#!/usr/bin/env python3
"""Build a reviewed MC diagnostic bridge in isolation and restore production."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--source-sha256', required=True)
p.add_argument('--header-sha256', required=True)
a = p.parse_args()
root = Path(__file__).resolve().parents[1]
out = root/'artifacts/ts1f-mc-diagnostic'
source = root/'native/firewire.c'
header = root/'native/mc_diagnostic.h'
baseline = source.read_bytes()
digest = lambda b: hashlib.sha256(b).hexdigest()
assert digest(baseline) == 'f0d72de556fd67ddff7b08c1188e90ea4fd9b4d9ee3bcf57193de18d6d3fd898'
assert not header.exists(), 'Do not overwrite an independent production header'
trial_source = (out/'firewire.c').read_bytes()
trial_header = (out/'mc_diagnostic.h').read_bytes()
assert digest(trial_source) == a.source_sha256
assert digest(trial_header) == a.header_sha256
env = dict(os.environ,
           ZIG_GLOBAL_CACHE_DIR=str(root/'.toolchains/zig-global-cache'),
           ZIG_LOCAL_CACHE_DIR=str(root/'.toolchains/zig-local-cache'))
build = [str(root/'tools/cross-build-arm.sh')]
try:
    source.write_bytes(trial_source)
    header.write_bytes(trial_header)
    subprocess.run(build, cwd=root, env=env, check=True)
    shutil.copy2(root/'target/aarch64-unknown-linux-musl/release/phaseone', out/'phaseone.mc-diagnostic')
finally:
    source.write_bytes(baseline)
    header.unlink(missing_ok=True)
    # Restore the ordinary release artifact as well as its source, including
    # when the experimental build failed. Never install either executable.
    subprocess.run(build, cwd=root, env=env, check=True)
assert digest(source.read_bytes()) == digest(baseline)
for path in [out/'phaseone.mc-diagnostic', root/'target/aarch64-unknown-linux-musl/release/phaseone']:
    print(digest(path.read_bytes()), path)
print('Production source restored, ordinary release rebuilt; no deployment or hardware action.')
