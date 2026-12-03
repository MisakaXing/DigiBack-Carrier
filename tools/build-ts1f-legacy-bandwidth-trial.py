#!/usr/bin/env python3
"""Build an isolated LightPhase 4608-unit IRM trial; restore production source."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess

root = Path(__file__).resolve().parents[1]
source = root / 'native/firewire.c'
original = source.read_bytes()
expected = 'f0d72de556fd67ddff7b08c1188e90ea4fd9b4d9ee3bcf57193de18d6d3fd898'
if hashlib.sha256(original).hexdigest() != expected:
    raise SystemExit('Production bridge changed; review the trial against the new source first')
out = root / 'artifacts/ts1f-legacy-bandwidth'
out.mkdir(parents=True, exist_ok=True)
candidate = original.decode()

def replace_once(old, new):
    global candidate
    if candidate.count(old) != 1:
        raise SystemExit('Trial source anchor missing or ambiguous: ' + old)
    candidate = candidate.replace(old, new)

replace_once('uint32_t resource_handle, context_handle, channel;',
             'uint32_t resource_handle, context_handle, channel, requested_bandwidth;')
replace_once('static int receive_event(P1Fw *f, const void *data, size_t length) {', '''/* Static conditional match to the extracted Windows legacy stack, not a
 * claim about the user's actual Windows runtime or the cause of 9W hangs.
 * Limit this experiment to the observed complete LightPhase geometry. */
static uint32_t trial_bandwidth(uint32_t stride, uint32_t slots, uint32_t speed) {
    return stride == 2048 && slots == 6277 && speed == 1 ? 4608U : BANDWIDTH_EXCLUSIVE;
}

static int receive_event(P1Fw *f, const void *data, size_t length) {''')
replace_once('r->bandwidth != BANDWIDTH_EXCLUSIVE',
             'r->bandwidth != (int32_t)f->requested_bandwidth')
replace_once('f->channel = (uint32_t)r->channel; f->resource_ready = 1;', '''f->channel = (uint32_t)r->channel; f->resource_ready = 1;
        if (f->requested_bandwidth == 4608U)
            fprintf(stderr, "LightPhase IRM trial: allocated %u units, channel %u\\n",
                    f->requested_bandwidth, f->channel);''')
replace_once('    struct fw_cdev_allocate_iso_resource resource = {',
             '    f->requested_bandwidth = trial_bandwidth(stride, slots, speed);\n    struct fw_cdev_allocate_iso_resource resource = {')
replace_once('.bandwidth = BANDWIDTH_EXCLUSIVE\n',
             '.bandwidth = f->requested_bandwidth\n')
(out / 'firewire.c').write_text(candidate)
shutil.copy2(root / 'native/firewire.h', out / 'firewire.h')
env = os.environ.copy()
env.update(ZIG_GLOBAL_CACHE_DIR=str(root / '.toolchains/zig-global-cache'),
           ZIG_LOCAL_CACHE_DIR=str(root / '.toolchains/zig-local-cache'))
try:
    source.write_text(candidate)
    subprocess.run([str(root / 'tools/cross-build-arm.sh')], cwd=root, env=env, check=True)
    shutil.copy2(root / 'target/aarch64-unknown-linux-musl/release/phaseone', out / 'phaseone.legacy-bandwidth')
finally:
    source.write_bytes(original)
assert hashlib.sha256(source.read_bytes()).hexdigest() == expected
# Keep the ordinary release path suitable for subsequent production deployment.
subprocess.run([str(root / 'tools/cross-build-arm.sh')], cwd=root, env=env, check=True)
for name in ['firewire.c', 'phaseone.legacy-bandwidth']:
    p = out / name
    print(hashlib.sha256(p.read_bytes()).hexdigest(), p)
print('Production bridge restored; no hardware, service or installed executable changed.')
