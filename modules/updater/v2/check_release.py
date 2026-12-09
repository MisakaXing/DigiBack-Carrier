#!/usr/bin/env python3
"""Offline release smoke check. Does not open a camera or start the UI."""
import argparse
import json
from pathlib import Path
import subprocess

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('release', type=Path)
p.add_argument('--with-wb', action='store_true')
a=p.parse_args()
try:
    r=subprocess.run([str(a.release/'bin/phaseone-raw'),'models'],capture_output=True,text=True,check=True,timeout=15)
    models=json.loads(r.stdout)
    if type(models.get('schema_version')) is not int or models.get('schema_version') != 1 or not isinstance(models.get('factory_models'), list) or len(models['factory_models']) != 60:
        raise ValueError('unexpected camera catalog')
    if a.with_wb:
        r=subprocess.run([str(a.release/'bin/phaseone-wb')],input=json.dumps({'schema_version':1,'operation':'presets','model_id':80}),capture_output=True,text=True,check=True,timeout=15)
        wb=json.loads(r.stdout)
        if type(wb.get('schema_version')) is not int or wb.get('schema_version') != 1 or 'error' in wb:
            raise ValueError('WB self-check failed')
    print(json.dumps({'ok':True,'hardware_accessed':False,'catalog_count':60,'wb_checked':a.with_wb}))
except (OSError,subprocess.SubprocessError,ValueError,KeyError,TypeError,AttributeError) as e:
    raise SystemExit('release self-check failed: '+str(e))
