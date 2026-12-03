#!/usr/bin/env python3
"""On-board build only. Never installs/loads drivers, changes services or power.

Default --plan is read-only. --build uses the board's matched headers and saved
FireWire core symbol table; output stays in a unique trial build directory.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--source-dir',type=Path,required=True)
p.add_argument('--build',action='store_true')
a=p.parse_args()
source=a.source_dir.resolve()
manifest=json.loads((source/'manifest.json').read_text())
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
for name in ['ohci.c','Makefile']:
    assert sha(source/name)==manifest['files'][name]['sha256'], 'Source manifest mismatch: '+name
assert os.uname().machine=='aarch64' and os.uname().release=='6.1.141'
compat=Path('/proc/device-tree/compatible').read_bytes().split(b'\0')
assert b'rockchip,rk3566' in compat
pci=Path('/sys/bus/pci/devices/0000:01:00.0')
assert (pci/'vendor').read_text().strip()=='0x1106' and (pci/'device').read_text().strip()=='0x3403'
headers=Path('/usr/src/linux-headers-6.1-rockchip')
previous=Path('/userdata/phaseone/driver-guid')
assert (headers/'Makefile').is_file() and (headers/'Module.symvers').is_file()
symbols=previous/'Module.symvers'
assert symbols.is_file() and symbols.stat().st_size>0
assert 'fw_card_add' in symbols.read_text()
inputs={}
for name in ['core.h','ohci.h']:
    path=previous/name
    assert path.is_file(), 'Missing matched original FireWire header '+str(path)
    inputs[name]={'path':str(path),'sha256':sha(path)}
module=Path('/lib/modules/6.1.141/extra/firewire-ohci.ko')
original=sha(module)
plan={'action':'build-only' if a.build else 'plan','headers':str(headers),
      'headers_symbols_sha256':sha(headers/'Module.symvers'),
      'firewire_core_symbols':str(symbols),'firewire_core_symbols_sha256':sha(symbols),
      'additional_headers':inputs,'disk_module_sha256_before':original,
      'running_module_changed':False,'service_changes':False,'power_changes':False}
print(json.dumps(plan),flush=True)
if not a.build:raise SystemExit(0)
dest=Path('/userdata/phaseone')/('driver-scbf-build-'+time.strftime('%Y%m%d-%H%M%S'))
dest.mkdir(exist_ok=False)
for name in ['ohci.c','Makefile']:
    shutil.copy2(source/name,dest/name)
for name,entry in inputs.items():
    shutil.copy2(entry['path'],dest/name)
cmd=['make','-C',str(headers),'M='+str(dest),'KBUILD_EXTRA_SYMBOLS='+str(symbols),
     'KCFLAGS=-Werror','-j1','modules']
with (dest/'build.log').open('w') as log:
    result=subprocess.run(cmd,stdout=log,stderr=subprocess.STDOUT)
plan.update(build_directory=str(dest),command=cmd,exit_code=result.returncode)
assert sha(module)==original,'Independent disk module changed during build'
if result.returncode:
    (dest/'build-result.json').write_text(json.dumps(plan,indent=2)+'\n')
    print((dest/'build.log').read_text()[-7000:])
    raise SystemExit(result.returncode)
candidate=dest/'firewire-ohci.ko'
info=subprocess.check_output(['modinfo',str(candidate)],text=True)
assert '6.1.141' in info and 'scbf:' in info and 'scbf_abi:' in info and 'guid:' in info
plan.update(candidate=str(candidate),candidate_sha256=sha(candidate),modinfo=info,
            disk_module_sha256_after=sha(module),built_not_loaded=True)
(dest/'build-result.json').write_text(json.dumps(plan,indent=2)+'\n')
print(json.dumps(plan,indent=2),flush=True)
