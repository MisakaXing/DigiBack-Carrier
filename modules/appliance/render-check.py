#!/usr/bin/env python3
import os,json,subprocess,resource,time,hashlib
from pathlib import Path
b=Path('/userdata/phaseone/software-20261117/render-h25')
env=dict(os.environ,DISPLAY=':0',XAUTHORITY='/var/run/lightdm/root/:0',QT_QPA_PLATFORM='xcb',QT_XCB_GL_INTEGRATION='xcb_egl',XDG_RUNTIME_DIR='/run/user/0')
args=['/userdata/phaseone/app/current/bin/phaseone-viewer','--render',str(b/'meta.json'),'--output',str(b/'developed.jpg'),'--wb','camera-auto','--render-options',json.dumps({'wb_mode':'auto','color_pipeline':'c1-lightphase-v9','c1_profile':'Outdoor Daylight'})]
start=time.monotonic()
with (b/'render.log').open('w') as f:r=subprocess.run(args,env=env,stdout=f,stderr=subprocess.STDOUT,timeout=120)
report={'returncode':r.returncode,'elapsed_seconds':time.monotonic()-start,'peak_rss_kib':resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss}
if r.returncode==0:
 result=json.loads((b/'developed.jpg.json').read_text())
 for k in ['dimensions','wb','wb_method','wb_body_calibration','gpu','renderer','jpeg_encoder','signal_status']:report[k]=result.get(k)
 report['jpeg_sha256']=hashlib.sha256((b/'developed.jpg').read_bytes()).hexdigest()
else:report['log_tail']=(b/'render.log').read_text()[-2000:]
(b/'validation.json').write_text(json.dumps(report,indent=2));print(json.dumps(report));raise SystemExit(r.returncode)
