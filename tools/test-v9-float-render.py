#!/usr/bin/env python3
"""Verify actual GPU camera-matrix output preserves signed and >1 values."""
import argparse,json,struct,subprocess
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('--viewer',required=True);p.add_argument('--output',required=True);a=p.parse_args()
d=Path(a.output).resolve();d.mkdir(parents=True,exist_ok=True)
w,h=64,48
row0=[30000 if x%2==0 else 50000 for x in range(w)]
row1=[12000 if x%2==0 else 30000 for x in range(w)]
values=(row0+row1)*(h//2)
(d/'sensor.bin').write_bytes(struct.pack('<'+'H'*len(values),*values))
meta={'raw_width':w,'raw_height':h,'crop':[2,2,w-4,h-4],'cfa':'GBRG','raw_file':'sensor.bin','model':'LightPhase','color_matrix':[4,-4,0,0,1,0,0,0,2]}
(d/'meta.json').write_text(json.dumps(meta))
options={'color_pipeline':'c1-lightphase-v9','wb_gains':[1,1,1]}
r=subprocess.run([str(Path(a.viewer).resolve()),'--render',str(d/'meta.json'),'--output',str(d/'float.jpg'),'--render-options',json.dumps(options)],capture_output=True,text=True,timeout=60)
assert r.returncode==0,r.stdout+r.stderr
x=json.loads(r.stdout.splitlines()[-1]);expected=[-72000/65535,30000/65535,100000/65535]
assert x['gpu_intermediate_format']=='RGBA32F'
for field in ['gpu_linear_min','gpu_linear_max']:
 assert max(abs(v-e) for v,e in zip(x[field],expected))<2e-5,(field,x[field],expected)
assert x['color_pipeline']=='c1-lightphase-v9' and x['dimensions']==[60,44]
assert x['gpu'] and x['pre_lut_adu_gain']==1
(d/'report.json').write_text(json.dumps(x,indent=2))
print(json.dumps({'passed':True,'renderer':x['renderer'],'min':x['gpu_linear_min'],'max':x['gpu_linear_max']}))
