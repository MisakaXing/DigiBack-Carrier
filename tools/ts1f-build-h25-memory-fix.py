#!/usr/bin/env python3
"""Build and validate the staged H25 memory fix while capture is stopped."""
import hashlib
import json
from pathlib import Path
import subprocess
import time

base = Path('/userdata/phaseone')
source = base/'source'
result = {'started_unix_ms': round(time.time()*1000), 'steps': [], 'status': 'running'}
report = base/'h25-memory-fix-20261115.result.json'
try:
    if subprocess.run(['pgrep', '-x', 'phaseone'], stdout=subprocess.DEVNULL).returncode == 0:
        raise RuntimeError('Stop capture before building')
    deps = source/'deps'
    manifests = json.loads((deps/'pillow-deps-20261115.json').read_text())
    packages = []
    for item in manifests:
        package = deps/item['file']
        if hashlib.sha256(package.read_bytes()).hexdigest() != item['sha256']:
            raise RuntimeError('Dependency SHA256 mismatch')
        packages.append(str(package))
    steps = [
        ['dpkg', '-i', *packages],
        ['python3', '-c', 'from PIL import Image; print("Pillow", Image.__version__)'],
        ['cmake', '--build', str(base/'build'), '--target', 'phaseone-viewer', '--parallel', '1'],
        ['cmake', '-S', str(source/'tests/egl-tiles-cmake'), '-B', str(base/'tests/egl-tiles-build'),
         '-DCMAKE_PREFIX_PATH='+str(base/'qt-sdk/usr')],
        ['cmake', '--build', str(base/'tests/egl-tiles-build'), '--parallel', '1'],
    ]
    for command in steps:
        print('RUN', command, flush=True)
        subprocess.run(command, check=True)
        result['steps'].append(command)
        report.write_text(json.dumps(result, indent=2))
    result['viewer_sha256'] = hashlib.sha256((base/'build/phaseone-viewer').read_bytes()).hexdigest()
    result['status'] = 'built'
except Exception as error:
    result['status'] = 'failed'
    result['error'] = str(error)
finally:
    result['finished_unix_ms'] = round(time.time()*1000)
    report.write_text(json.dumps(result, indent=2))
    print(json.dumps(result), flush=True)
if result['status'] == 'failed':
    raise SystemExit(1)
