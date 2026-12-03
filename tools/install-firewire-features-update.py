#!/usr/bin/env python3
"""Staged ARM deployment with backups, no camera required for acceptance."""
from pathlib import Path
from datetime import datetime,timezone
import hashlib,json,os,shutil,subprocess,sys,tarfile

base=Path('/root/phaseone-arm-20261024');release=(base/'current').resolve()
out=base/'evidence/mouse-models-20261028';out.mkdir(parents=True,exist_ok=True)
backup=base/'source-before-firewire-features-20261028.tgz'

def digest(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def replace(src,dst):
    tmp=dst.with_name(dst.name+'.features-new');shutil.copy2(src,tmp);tmp.chmod(0o755)
    with tmp.open('rb')as f:os.fsync(f.fileno())
    os.replace(tmp,dst)

if sys.argv[1]=='prepare':
    assert not backup.exists(),'Preserve existing source backup'
    with tarfile.open('/tmp/phaseone-features-source.tgz')as a:
        for m in a.getmembers():
            p=Path(m.name);assert not p.is_absolute() and '..' not in p.parts
            assert m.isdir() or m.isfile()
            assert p.parts[0]in['src','native','profiles','tests','qt','tools','docs','Cargo.toml','Cargo.lock','build.rs']
        with tarfile.open(backup,'w:gz')as saved:
            for name in ['src','native','profiles','tests','qt/main.cpp','Cargo.toml','Cargo.lock','build.rs']:
                if(release/name).exists():saved.add(release/name,arcname=name)
        a.extractall(release)
    with(out/'arm-qt-build.log').open('w')as log:
        subprocess.run(['cmake','--build','build/final','--parallel','2','--target','phaseone-viewer'],cwd=release,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=900)
    for name in ['features','mouse','keyboard']:
        exe=out/(name+'-ui-test')
        with(out/(name+'-ui-build.log')).open('w')as log:
            subprocess.run(['python3','tools/build-wb-ui-test.py','--build-dir','build/final','--source','tests/'+name+'_ui.cpp','--output',str(exe)],cwd=release,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=300)
        with(out/(name+'-ui.log')).open('w')as log:
            subprocess.run([str(exe),str(out/(name+'-ui-arm.json'))],env=dict(os.environ,QT_QPA_PLATFORM='offscreen'),stdout=log,stderr=subprocess.STDOUT,check=True,timeout=60)
    print(json.dumps({'prepared':True,'qt_sha256':digest(release/'build/final/phaseone-viewer')}),flush=True)
elif sys.argv[1]=='install':
    cli=base/'bin/phaseone';qt=release/'build/qt/phaseone-viewer';incoming=Path('/tmp/phaseone-features-cli')
    assert digest(incoming)==sys.argv[2]
    assert all(json.loads((out/(n+'-ui-arm.json')).read_text())['passed']for n in ['features','mouse','keyboard'])
    backups={cli:cli.with_name('phaseone.before-firewire-features-20261028'),qt:qt.with_name('phaseone-viewer.before-firewire-features-20261028')}
    assert all(not p.exists()for p in backups.values())
    settings=base/'wb-settings.ini';before=digest(settings)
    subprocess.run(['systemctl','stop','phaseone-viewer.service'],check=True,timeout=30)
    try:
        for dst,saved in backups.items():shutil.copy2(dst,saved)
        replace(incoming,cli);replace(release/'build/final/phaseone-viewer',qt)
        assert digest(settings)==before
        record={'utc':datetime.now(timezone.utc).isoformat(),'cli_sha256':digest(cli),'qt_sha256':digest(qt),'wb_settings_sha256':before,'backups':{str(k):str(v)for k,v in backups.items()},'source_backup':str(backup),'capture_delay_ms':5000,'hardware_validation':'camera-free model/feature/UI tests; real uinput EGLFS paths tested separately','physical_mouse':'receiver reset; awaiting original input-event confirmation'}
        (out/'deployment.json').write_text(json.dumps(record,indent=2)+'\n');os.sync();print(json.dumps(record),flush=True)
    except Exception:
        for dst,saved in backups.items():
            if saved.exists():replace(saved,dst)
        raise
    finally:subprocess.run(['systemctl','start','phaseone-viewer.service'],check=True,timeout=30)
else:raise SystemExit('prepare or install SHA256')
