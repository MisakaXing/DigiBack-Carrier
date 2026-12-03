"""Offline build for the independent host-to-host diagnostic only."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

base = Path(__file__).resolve().parent
w = base.parent
t = w / '.toolchains/rustup/toolchains/stable-aarch64-apple-darwin'
out = base / 'artifacts/iso-link-test'
out.mkdir(exist_ok=True)
e = dict(os.environ)
e.update(CARGO_HOME=str(w / '.toolchains/cargo'), RUSTUP_HOME=str(w / '.toolchains/rustup'), PATH=str(t / 'bin') + ':' + e['PATH'])
e.pop('RUSTFLAGS', None)
e.pop('CARGO_ENCODED_RUSTFLAGS', None)
for name, args in [('tests.log', ['cargo', 'test', '--offline', '--bin', 'iso-link-test']),
                   ('build.log', ['cargo', 'build', '--offline', '--release', '--target', 'aarch64-unknown-linux-musl', '--bin', 'iso-link-test'])]:
    if name == 'build.log':
        e.update(CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER=str(t / 'lib/rustlib/aarch64-apple-darwin/bin/rust-lld'), RUSTFLAGS='-C linker-flavor=ld.lld', CARGO_PROFILE_RELEASE_STRIP='symbols')
    p = subprocess.run(args, cwd=base / 'backend', env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / name).write_bytes(p.stdout)
    print(name, p.returncode, p.stdout.decode()[-1800:])
    if p.returncode:
        raise SystemExit(p.returncode)
p = out / 'iso-link-test'
shutil.copy2(base / 'backend/target/aarch64-unknown-linux-musl/release/iso-link-test', p)
manifest = {str(x.relative_to(base)): {'sha256': hashlib.sha256(x.read_bytes()).hexdigest(), 'bytes': x.stat().st_size} for x in [*sorted((base / 'backend/src').rglob('*.rs')), p]}
(out / 'manifest.json').write_text(json.dumps(manifest, indent=2))
print(manifest[str(p.relative_to(base))])
