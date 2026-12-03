#!/usr/bin/env python3
"""Verify the actual Qt/XCB GPU path without camera transactions."""
import array
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time
from PIL import Image

base = Path('/userdata/phaseone')
root = base/'tests/h25-memory-20261115'
root.mkdir(exist_ok=False)
env = os.environ.copy()
env.update(DISPLAY=':0', XAUTHORITY='/var/run/lightdm/root/:0', QT_QPA_PLATFORM='xcb',
           QT_XCB_GL_INTEGRATION='xcb_egl', PHASEONE_HEADLESS_EGL='0',
           PHASEONE_IIQ_TOOL=str(base/'source/tools/package_h25_iiq.py'))
env.pop('EGL_PLATFORM', None)
options = {'color_pipeline': 'c1-lightphase-v9', 'c1_profile': 'Outdoor Daylight',
           'wb_mode': 'locked', 'wb_gains': [1.5, 1, 1.2], 'factory_defects': False}
result = {'status': 'running', 'renders': {}}

def run(name, binary, meta, output, opts, export=False):
    command = [str(binary), '--render', str(meta), '--output', str(output),
               '--render-options', json.dumps(opts)] + (['--export-iiq'] if export else [])
    min_available = None
    peak_rss = 0
    started = time.monotonic()
    with (root/(name+'.log')).open('w') as log:
        child = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=env)
        while child.poll() is None:
            memory = {line.split(':')[0]: int(line.split()[1]) for line in Path('/proc/meminfo').read_text().splitlines() if len(line.split()) >= 2}
            available = memory['MemAvailable']
            min_available = available if min_available is None else min(min_available, available)
            try:
                for line in Path(f'/proc/{child.pid}/status').read_text().splitlines():
                    if line.startswith(('VmRSS:', 'VmHWM:')):
                        peak_rss = max(peak_rss, int(line.split()[1]))
            except FileNotFoundError:
                pass
            if time.monotonic()-started > 150:
                child.terminate()
                try: child.wait(timeout=10)
                except subprocess.TimeoutExpired: child.kill(); child.wait()
                raise RuntimeError(name+' timed out')
            time.sleep(.2)
        if child.returncode:
            raise RuntimeError(name+' failed: '+str(child.returncode))
    report = json.loads(Path(str(output)+'.json').read_text())
    entry = {'elapsed_seconds': time.monotonic()-started, 'peak_rss_kib': peak_rss,
             'minimum_system_mem_available_kib': min_available,
             'dimensions': report['dimensions'], 'gpu': report['renderer'],
             'gpu_float_tile_rows': report.get('gpu_float_tile_rows'),
             'signal_p99': report['signal_p99'], 'iiq': report.get('iiq'),
             'jpeg_sha256': hashlib.sha256(output.read_bytes()).hexdigest()}
    result['renders'][name] = entry
    return report

def fixture(name, width, height, crop, rotate=0):
    folder = root/name
    folder.mkdir()
    raw = folder/'sensor.bin'
    with raw.open('wb') as file:
        for y in range(height):
            row = array.array('H', ((x*37+y*71+x*y)%30000+4000 for x in range(width)))
            if os.sys.byteorder != 'little': row.byteswap()
            file.write(row.tobytes())
    meta = {'raw_width': width, 'raw_height': height, 'crop': crop, 'cfa': 'GBRG',
            'raw_file': 'sensor.bin', 'model': 'H 25', 'model_id': 80,
            'serial': 'TEST-H25', 'calibration_available': False,
            'color_matrix': [1,0,0,0,1,0,0,0,1], 'iso': 50, 'software_gain': 1,
            'white_level': 65535, 'black_correction': False,
            'display_rotation_clockwise_degrees': rotate}
    path = folder/'meta.json'
    path.write_text(json.dumps(meta))
    return path

try:
    if subprocess.run(['pgrep', '-x', 'phaseone'], stdout=subprocess.DEVNULL).returncode == 0:
        raise RuntimeError('Stop camera reception before offline validation')
    binary = base/'build/phaseone-viewer'
    small = fixture('odd-crop', 521, 529, [3,5,511,517])
    old = root/'reference.jpg'
    new = root/'tiled.jpg'
    run('old-small', base/'backups/20261114/viewer.before-tiled-gpu', small, old, options)
    run('tiled-small', binary, small, new, options)
    with Image.open(old) as a, Image.open(new) as b:
        assert a.size == b.size and a.convert('RGB').tobytes() == b.convert('RGB').tobytes(), 'Qt GPU strip seam/pixel regression'
    result['small_comparison'] = 'decoded RGB pixels exactly equal to frozen original GPU renderer'
    large = fixture('full-h25', 4134, 5488, [26,22,4096,5455], 90)
    report = run('full-h25', binary, large, root/'full-h25.jpg', options)
    assert report['dimensions'] == [5455,4096] and report['signal_p99'] > 256
    assert report['gpu_float_tile_rows'] == 256
    frame = base/'photos/continuous-20261114-155621-600-4274-1/frame-000002'
    assert not (frame/'capture.IIQ').exists(), 'Do not overwrite an existing IIQ'
    actual = run('saved-frame-iiq', binary, frame/'meta.json', frame/'developed.jpg',
                 {'color_pipeline':'c1-lightphase-v9','c1_profile':'Outdoor Daylight',
                  'wb_mode':'auto','wb_method':'camera-auto'}, True)
    assert actual['iiq']['status'] == 'saved', actual['iiq']
    result['status'] = 'passed'
except Exception as error:
    result['status'] = 'failed'
    result['error'] = str(error)
finally:
    (root/'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result), flush=True)
if result['status'] != 'passed':
    raise SystemExit(1)
