#!/usr/bin/env python3
"""Exercise real RAW -> GPU JPEG with recovered preset evidence and WB controls.

This uses an existing RAW without modifying it or operating camera hardware.
The expected preset values are supplied separately from the implementation.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

p=argparse.ArgumentParser()
p.add_argument('--viewer',required=True)
p.add_argument('--meta',required=True)
p.add_argument('--presets',required=True)
p.add_argument('--output',required=True)
a=p.parse_args()
out=Path(a.output).resolve();out.mkdir(parents=True,exist_ok=True)
meta=Path(a.meta).resolve();m=json.loads(meta.read_text())
raw=meta.parent/m['raw_file'];before=hashlib.sha256(raw.read_bytes()).hexdigest()
records=[]
def render(name,options,success=True):
    jpg=out/(name+'.jpg')
    result=subprocess.run([str(Path(a.viewer).resolve()),'--render',str(meta),'--output',str(jpg),'--render-options',json.dumps(options)],capture_output=True,text=True,timeout=45)
    if not success:
        assert result.returncode!=0 and not jpg.exists(),result.stdout+result.stderr
        return
    assert result.returncode==0,result.stdout+result.stderr
    r=json.loads(result.stdout.splitlines()[-1]);assert r['gpu']
    assert r['dimensions']==m['crop'][2:]
    assert r['raw_sha256']==before
    records.append(r);return r

expected=json.loads(Path(a.presets).read_text())
for entry in expected['lightphase_named_whitebalances']:
    mode=entry['label'];g=entry['green_normalized_rgb']
    r=render(mode,{'wb_mode':mode})
    assert max(abs(x-y) for x,y in zip(r['wb'],g))<2e-6,(mode,r['wb'],g)
    manual=render(mode+'-manual',{'wb_gains':g})
    assert (out/(mode+'.jpg')).read_bytes()==(out/(mode+'-manual.jpg')).read_bytes(),mode
auto=render('auto',{'wb_mode':'auto','wb_method':'camera-auto','wb_auto_strength':1})
reference=render('auto-zero-strength',{'wb_mode':'auto','wb_method':'camera-auto','wb_auto_strength':0})
day=next(x['green_normalized_rgb'] for x in expected['lightphase_named_whitebalances'] if x['label']=='daylight')
shot=m.get('as_shot_wb',day);shot=[x/shot[1] for x in shot]
assert max(abs(x-y) for x,y in zip(reference['wb'],shot))<2e-6
c0=render('custom-5000',{'wb_mode':'custom-temperature','wb_temperature':5000,'wb_tint':0})
c1=render('custom-5000-tint20',{'wb_mode':'custom-temperature','wb_temperature':5000,'wb_tint':20})
for c in (0,2):assert abs(c1['wb'][c]/c0['wb'][c]-1.2)<2e-6
render('invalid-strength',{'wb_auto_strength':2},False)
render('invalid-mode',{'wb_mode':'unknown'},False)
assert hashlib.sha256(raw.read_bytes()).hexdigest()==before
summary={'passed':True,'raw_unchanged_sha256':before,'checks':['seven-native-presets','preset-JPEG-equals-explicit-gains','real-GPU-full-resolution','automatic-mode','zero-strength-reference','recovered-linear-tint','invalid-options-rejected'],'renders':records}
(out/'report.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n')
print(json.dumps({'passed':True,'renders':len(records),'output':str(out)}))
