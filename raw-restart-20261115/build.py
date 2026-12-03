#!/usr/bin/env python3
"""Reproducible offline tests and ARM64 build; no target operations."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

base = Path(__file__).resolve().parent
workspace = base.parent
toolchain = workspace/'.toolchains/rustup/toolchains/stable-aarch64-apple-darwin'
environment = dict(os.environ)
environment.update(CARGO_HOME=str(workspace/'.toolchains/cargo'),
                   RUSTUP_HOME=str(workspace/'.toolchains/rustup'),
                   PATH=str(toolchain/'bin')+':'+environment.get('PATH', ''))
environment.pop('RUSTFLAGS', None)
environment.pop('CARGO_ENCODED_RUSTFLAGS', None)
out = base/'artifacts'
out.mkdir(exist_ok=True)

def run(name, argv, env):
    with (out/name).open('wb') as log:
        result = subprocess.run(argv, cwd=base/'backend', env=env,
                                stdout=log, stderr=subprocess.STDOUT)
    print(f'{name}: exit {result.returncode}', flush=True)
    if result.returncode:
        print((out/name).read_text()[-5000:])
        raise SystemExit(result.returncode)

run('tests.log', ['cargo', 'test', '--offline'], environment)
release = dict(environment)
release.update(CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER=str(toolchain/'lib/rustlib/aarch64-apple-darwin/bin/rust-lld'),
               RUSTFLAGS='-C linker-flavor=ld.lld', CARGO_PROFILE_RELEASE_STRIP='symbols')
run('build.log', ['cargo', 'build', '--offline', '--release', '--target', 'aarch64-unknown-linux-musl'], release)
binary = base/'backend/target/aarch64-unknown-linux-musl/release/phaseone_raw_backend'
shutil.copy2(binary, out/'phaseone-raw')
paths = sorted((base/'backend/src').glob('*.rs'))+[base/'backend/Cargo.toml', base/'backend/Cargo.lock', out/'phaseone-raw']
manifest = {str(p.relative_to(base)):{'bytes':p.stat().st_size,'sha256':hashlib.sha256(p.read_bytes()).hexdigest()} for p in paths}
(out/'build-manifest.json').write_text(json.dumps(manifest, indent=2)+'\n')
print(json.dumps(manifest['artifacts/phaseone-raw']), flush=True)
