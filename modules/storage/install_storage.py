#!/usr/bin/env python3
"""One-time storage setup. No existing partition is resized/formatted/deleted."""
import hashlib,json,shutil,subprocess,sys
from pathlib import Path
BASE=Path('/userdata/phaseone');WORK=BASE/'ui-20261118';SOURCE=WORK/'source'
def run(*args):return subprocess.run(list(map(str,args)),check=True)
if subprocess.check_output(['systemctl','is-active','phaseone-ts1f.service'],text=True).strip()!='active':raise SystemExit('GUI must be in the known paused baseline')
# Ensure no capture or render worker holds old photo files before copy.
code=(SOURCE/'modules/storage/photo_storage.py').read_text();ns={'__name__':'storage_install'};exec(compile(code,'photo_storage.py','exec'),ns)
if ns['writers_running']():raise SystemExit('capture/render still running')
backup=BASE/'backups/photo-storage-20261118';backup.mkdir(exist_ok=False)
run('dpkg','-i',WORK/'dosfstools.deb')
lib=Path('/usr/local/lib/phaseone');lib.mkdir(exist_ok=True)
for name,path in [('photo_storage.py','modules/storage/photo_storage.py'),('capture_spool.py','modules/storage/capture_spool.py'),('display-control.py','modules/appliance/display-control.py')]:shutil.copy2(SOURCE/path,lib/name)
run('python3',lib/'capture_spool.py','provision')
run('python3',lib/'photo_storage.py','initialize')
old=BASE/'photos';new=Path('/mnt/phaseone-internal/photos');records=[]
for src in old.rglob('*'):
    if src.is_symlink():raise RuntimeError('unexpected symlink in photo tree')
    rel=src.relative_to(old);dst=new/rel
    if src.is_dir():dst.mkdir(parents=True,exist_ok=True);continue
    if src.stat().st_size>=2**32:raise RuntimeError('file exceeds FAT32 single-file limit')
    dst.parent.mkdir(parents=True,exist_ok=True);shutil.copyfile(src,dst)
    def digest(p):
        with p.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
    a,b=digest(src),digest(dst)
    if a!=b:raise RuntimeError('photo copy digest mismatch')
    records.append({'path':str(rel),'size':src.stat().st_size,'sha256':a})
(backup/'migration-manifest.json').write_text(json.dumps(records,indent=2))
# Keep original photos intact as rollback data.
shutil.copy2(SOURCE/'modules/storage/phaseone-photo-storage.service','/etc/systemd/system/phaseone-photo-storage.service')
shutil.copy2(SOURCE/'modules/storage/phaseone-capture-work.service','/etc/systemd/system/phaseone-capture-work.service')
drop=Path('/etc/systemd/system/phaseone-ts1f.service.d/100-photo-volume.conf')
if drop.exists():raise RuntimeError('unexpected existing photo volume override')
drop.write_text('[Unit]\nWants=phaseone-photo-storage.service\nAfter=phaseone-photo-storage.service\n[Service]\nEnvironment=PHASEONE_PHOTO_DIR=/mnt/phaseone-internal/photos\n')
shutil.copy2(SOURCE/'modules/storage/120-capture-work.conf',drop.with_name('120-capture-work.conf'))
# Bound journals; the 64GiB fully allocated photo image cannot consume system reserve.
log=Path('/etc/systemd/journald.conf.d/phaseone-budget.conf');log.parent.mkdir(exist_ok=True)
if log.exists():shutil.copy2(log,backup/'journald-budget.conf')
log.write_text('[Journal]\nSystemMaxUse=256M\nSystemKeepFree=1G\nRuntimeMaxUse=64M\n')
run('systemctl','daemon-reload');run('systemctl','enable','--now','phaseone-photo-storage.service','phaseone-capture-work.service');run('systemctl','restart','systemd-journald.service');run('sync')
print(json.dumps({'copied_files':len(records),'copied_bytes':sum(x['size'] for x in records),'originals_retained':str(old),'photo_path':str(new)}))
