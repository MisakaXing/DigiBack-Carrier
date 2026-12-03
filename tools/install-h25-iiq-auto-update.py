#!/usr/bin/env python3
"""Deploy H25 automatic IIQ export and verify it with a saved frame, no camera."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

base=Path('/root/phaseone-arm-20261024')
release=(base/'current').resolve()
out=base/'evidence/h25-iiq-auto-20261104';out.mkdir(parents=True,exist_ok=True)
backup=base/'backups/h25-iiq-auto-20261104';backup.mkdir(parents=True,exist_ok=True)
exe=release/'build/qt/phaseone-viewer';cli=base/'bin/phaseone'
for path in (exe,cli):
    target=backup/path.name
    if not target.exists():shutil.copy2(path,target)

def build(command,name):
    with (out/name).open('w') as log:
        subprocess.run(command,cwd=release,env=dict(os.environ,CARGO_BUILD_JOBS='1'),
                       stdout=log,stderr=subprocess.STDOUT,timeout=1200,check=True)

subprocess.run(['systemctl','stop','phaseone-viewer.service'],check=True,timeout=30)
try:
    build(['cargo','build','--release','--locked'],'rust-release.log')
    build(['cmake','--build','build/qt','--parallel','1','--target','phaseone-viewer'],'qt-build.log')
    staged=cli.with_name('phaseone.iiq-auto-staged');shutil.copy2(release/'target/release/phaseone',staged)
    staged.chmod(0o755)
    with staged.open('rb') as f:os.fsync(f.fileno())
    os.replace(staged,cli)
    frame=Path('/root/Pictures/PhaseOne/continuous-20261104-094721-562-1580-1/frame-000004')
    meta=json.loads((frame/'meta.json').read_text())
    previous=json.loads((frame/'developed.jpg.json').read_text())
    options=previous['wb_options']
    env=dict(os.environ,QT_QPA_PLATFORM='offscreen',PHASEONE_HEADLESS_EGL='1',EGL_PLATFORM='surfaceless',
             XDG_RUNTIME_DIR='/run/user/0',PHASEONE_EXIF_TIMEZONE='Asia/Shanghai')
    jpeg=out/'frame4-export.jpg'
    command=[str(exe),'--render',str(frame/'meta.json'),'--output',str(jpeg),
             '--render-options',json.dumps(options),'--export-iiq']
    r=subprocess.run(command,env=env,text=True,capture_output=True,check=True,timeout=180)
    (out/'export.log').write_text(r.stdout+r.stderr)
    report=json.loads(r.stdout)
    assert report['gpu'] and report['dimensions']==[5455,4096]
    assert report['iiq']['status']=='saved', report.get('iiq')
    assert report['iiq']['details']['missing_fields']==[]
    sys.path.insert(0,str(release/'tools'))
    import package_h25_iiq as package
    spec=importlib.util.spec_from_file_location('iiq_compare',release/'tools/compare-iiq.py')
    compare=importlib.util.module_from_spec(spec);spec.loader.exec_module(compare)
    iiq=frame/'capture.IIQ';data=iiq.read_bytes();tags=package.private_tags(data)
    raw=(frame/'sensor-u16le.bin').read_bytes();tail=(frame/'transport-trailing.bin').read_bytes()
    assert tags[0x10f][2]==raw+tail
    assert tags[0x110][2]==(base/'calibration/CC001454.bin').read_bytes()
    assert tags[0x104][2]==50 and tags[0x105][2]==50
    parsed=compare.tiff_directories(data)
    assert len(parsed['root_ifd'])==17 and len(parsed['exif_ifd'])==9
    assert parsed['root_ifd']['0x0110']['text']=='H 25'
    assert parsed['exif_ifd']['0xa420']['text']=='00E058000050000000008405AE0039CE'
    (out/'tiff-exif.json').write_text(json.dumps(parsed,indent=2)+'\n')
    before=(iiq.stat().st_mtime_ns,hashlib.sha256(data).hexdigest())
    again=subprocess.run(['python3',str(release/'tools/package_h25_iiq.py'),'--meta',str(frame/'meta.json'),
                          '--preview',str(jpeg),'--render-report',str(jpeg)+'.json','--output',str(iiq)],
                         env=env,text=True,capture_output=True,check=True,timeout=90)
    repeated=json.loads(again.stdout)
    assert repeated['idempotent_existing'] and (iiq.stat().st_mtime_ns,hashlib.sha256(iiq.read_bytes()).hexdigest())==before
    record={'cli_sha256':hashlib.sha256(cli.read_bytes()).hexdigest(),
            'viewer_sha256':hashlib.sha256(exe.read_bytes()).hexdigest(),'gpu':report['gpu'],
            'saved_frame':str(frame),'iiq':str(iiq),'iiq_sha256':before[1],
            'sensor_and_tail_unchanged':True,'calibration_blob_unchanged':True,
            'root_IFD_entries':17,'EXIF_entries':9,'capture_time':report['iiq']['details']['capture_time'],
            'idempotent_export_verified':True,'live_back_powered':False,
            'physical_dark_verified':False,'capture_one_GUI_verified':False,
            'complete_capture_one_equivalence':False,'IIQ_report':report['iiq']['details']}
    (out/'deployment.json').write_text(json.dumps(record,indent=2)+'\n')
    os.sync()
except BaseException:
    for path in (exe,cli):shutil.copy2(backup/path.name,path)
    raise
finally:
    subprocess.run(['systemctl','start','phaseone-viewer.service'],check=True,timeout=30)
print(json.dumps(record),flush=True)
