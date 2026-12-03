#!/usr/bin/env python3
"""Exercise H25 WB on real RAW, then install the Qt update with a backup."""
import hashlib,json,os,shutil,subprocess
from pathlib import Path
base=Path('/root/phaseone-arm-20261024');release=(base/'current').resolve()
out=base/'evidence/h25-ui-fault-20261030';out.mkdir(exist_ok=True)
binary=release/'build/final/phaseone-viewer'
meta='/root/Pictures/PhaseOne/continuous-20261030-091457-546-4314-1/frame-000001/meta.json'
env=dict(os.environ,QT_QPA_PLATFORM='offscreen',PHASEONE_HEADLESS_EGL='1',EGL_PLATFORM='surfaceless',XDG_RUNTIME_DIR='/run/user/0')
cases=[('auto',{'wb_mode':'auto','wb_method':'camera-auto'}),('tungsten',{'wb_mode':'tungsten'}),('custom',{'wb_mode':'custom-temperature','wb_temperature':5500,'wb_tint':0})]
subprocess.run(['systemctl','stop','phaseone-viewer'],check=True,timeout=30)
try:
    with (out/'wb-build-single-thread.log').open('w') as log:
        subprocess.run(['cmake','--build','build/final','--parallel','1','--target','phaseone-viewer'],cwd=release,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=900)
    reports=[]
    for name,options in cases:
        result=subprocess.run([str(binary),'--render',meta,'--output',str(out/('wb-'+name+'.jpg')),'--render-options',json.dumps(options)],env=env,text=True,capture_output=True,timeout=60)
        (out/('wb-'+name+'.log')).write_text(result.stdout+result.stderr)
        result.check_returncode();report=json.loads(result.stdout)
        assert report['dimensions']==[5455,4096] and report['gpu']
        assert report['wb_mode']==options['wb_mode']
        if name=='auto':assert 'h25-daylight-adapted' in report['wb_method']
        reports.append(report)
    target=release/'build/qt/phaseone-viewer';backup=target.with_name('phaseone-viewer.before-h25-wb-open-20261030')
    if not backup.exists():shutil.copy2(target,backup)
    staged=target.with_name('phaseone-viewer.wb-new');shutil.copy2(binary,staged);staged.chmod(0o755)
    with staged.open('rb') as f:os.fsync(f.fileno())
    os.replace(staged,target);os.sync()
finally:
    subprocess.run(['systemctl','start','phaseone-viewer'],check=True,timeout=30)
record={'qt_sha256':hashlib.sha256(target.read_bytes()).hexdigest(),'backup':str(backup),'gpu_cases':[{'mode':r['wb_mode'],'method':r['wb_method'],'wb':r['wb'],'dimensions':r['dimensions']}for r in reports]}
(out/'wb-deployment.json').write_text(json.dumps(record,indent=2)+'\n');print(json.dumps(record),flush=True)
