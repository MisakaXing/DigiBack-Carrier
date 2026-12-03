#!/usr/bin/env python3
"""Run the offline EGLFS picker/redevelop reproduction; retain each observation."""
import json,os,shutil,subprocess,time
from pathlib import Path
base=Path('/root/phaseone-arm-20261024')
out=base/'evidence/h25-ui-fault-20261030';out.mkdir(exist_ok=True)
source=Path('/root/Pictures/PhaseOne/continuous-20261030-091457-546-4314-1/frame-000001')
fixture=out/'fixture';fixture.mkdir(exist_ok=True)
for name in ['meta.json','developed.jpg']:shutil.copy2(source/name,fixture/name)
raw=fixture/'sensor-u16le.bin'
if not raw.exists():raw.symlink_to(source/'sensor-u16le.bin')
env=dict(os.environ,QT_QPA_PLATFORM='eglfs',QT_QPA_EGLFS_INTEGRATION='eglfs_kms',QT_QPA_EGLFS_KMS_CONFIG=str(base/'eglfs.json'),XDG_RUNTIME_DIR='/run/user/0',PHASEONE_SETTINGS_FILE=str(out/'test-settings.ini'),PHASEONE_CLI='/bin/false')
def emit(record):
    line=json.dumps(record);print(line,flush=True)
    with (out/'observations.jsonl').open('a') as f:f.write(line+'\n');f.flush();os.fsync(f.fileno())
subprocess.run(['systemctl','stop','phaseone-viewer'],check=True,timeout=30)
proc=None
try:
    with (out/'ui.log').open('w') as log:
        proc=subprocess.Popen(['/tmp/h25-ui-stress',str(fixture/'developed.jpg')],env=env,stdout=log,stderr=subprocess.STDOUT)
        start=time.monotonic()
        while proc.poll() is None and time.monotonic()-start<65:
            emit({'seconds':round(time.monotonic()-start,1),'pid':proc.pid,'memory':Path('/proc/meminfo').read_text(),'ui_tail':(out/'ui.log').read_text(errors='replace')[-1500:]})
            time.sleep(1)
        if proc.poll() is None:proc.terminate();proc.wait(timeout=10)
        emit({'exit':proc.returncode,'kernel_tail':subprocess.run(['dmesg'],capture_output=True,text=True).stdout[-10000:]})
finally:
    if proc and proc.poll() is None:proc.kill()
    subprocess.run(['systemctl','start','phaseone-viewer'],timeout=30)
