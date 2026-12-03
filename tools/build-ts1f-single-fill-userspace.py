#!/usr/bin/env python3
"""Cross-build the diagnostic in an isolated source tree; never deploys."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'artifacts/ts1f-single-fill'
stage=Path(tempfile.mkdtemp(prefix='phaseone-scbf-build-'))
for name in ['Cargo.toml','Cargo.lock','build.rs']:
    shutil.copy2(ROOT/name,stage/name)
for name in ['src','profiles','fixtures']:
    (stage/name).symlink_to(ROOT/name,target_is_directory=True)
(stage/'native').mkdir()
for name in ['firewire.c','firewire.h','scbf_diagnostic.h']:
    shutil.copy2(OUT/name,stage/'native'/name)
shutil.copy2(ROOT/'native/leaf_scsi.c',stage/'native/leaf_scsi.c')
rust=ROOT/'.toolchains/rustup/toolchains/stable-aarch64-apple-darwin'
env=dict(os.environ,
    RUSTUP_HOME=str(ROOT/'.toolchains/rustup'),CARGO_HOME=str(ROOT/'.toolchains/cargo'),
    RUSTC=str(rust/'bin/rustc'),CARGO_TARGET_DIR=str(OUT/'cargo-target'),
    ZIG_GLOBAL_CACHE_DIR=str(ROOT/'.toolchains/zig-global-cache'),
    ZIG_LOCAL_CACHE_DIR=str(OUT/'zig-local-cache'),
    CC_aarch64_unknown_linux_musl=str(ROOT/'tools/zigcc-aarch64'),
    AR_aarch64_unknown_linux_musl=str(ROOT/'.toolchains/zig/ziglang/zig')+' ar --format=gnu',
    RANLIB_aarch64_unknown_linux_musl=str(ROOT/'.toolchains/zig/ziglang/zig')+' ar s',
    CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER=str(rust/'lib/rustlib/aarch64-apple-darwin/bin/rust-lld'),
    RUSTFLAGS='-C linker-flavor=ld.lld')
cmd=[str(rust/'bin/cargo'),'build','--offline','--release','--locked',
     '--target','aarch64-unknown-linux-musl','--manifest-path',str(stage/'Cargo.toml'),'-j','2']
with (OUT/'arm-userspace-build.log').open('w') as log:
    p=subprocess.run(cmd,env=env,stdout=log,stderr=subprocess.STDOUT)
if p.returncode:
    print((OUT/'arm-userspace-build.log').read_text()[-7000:])
    raise SystemExit(p.returncode)
binary=OUT/'phaseone.scbf-diagnostic'
shutil.copy2(OUT/'cargo-target/aarch64-unknown-linux-musl/release/phaseone',binary)
data=binary.read_bytes()
assert data[:4]==b'\x7fELF' and int.from_bytes(data[18:20],'little')==183
assert b'PHASEONE_SCBF_DIAGNOSTIC_DIR' in data and b'p1-scbf-payload-v1' in data
record={'scope':'isolated ARM64 Linux musl userspace build; not a kernel build or hardware test',
    'binary':str(binary),'sha256':hashlib.sha256(data).hexdigest(),'bytes':len(data),
    'stage':str(stage),'command':cmd,'exit_code':0,
    'production_native_sha256':hashlib.sha256((ROOT/'native/firewire.c').read_bytes()).hexdigest()}
(OUT/'arm-userspace-build.json').write_text(json.dumps(record,indent=2)+'\n')
print(json.dumps(record,indent=2))
