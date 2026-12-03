#!/usr/bin/env python3
"""Build application-only packages and activate with a backed-up legacy UI fallback."""
import json,os,shutil,subprocess
from pathlib import Path
BASE=Path('/userdata/phaseone');WORK=BASE/'software-20261117';SOURCE=WORK/'source'
UP=SOURCE/'modules/updater/phaseone_update.py'; LIB=Path('/usr/local/lib/phaseone')
ROOT=BASE/'app'; BASELINE='2026.11.17-baseline'; RELEASE='2026.11.17-1'
def run(*args):
 print('RUN',args,flush=True);subprocess.run([str(x) for x in args],check=True)
def update(*args):run('python3',UP,'--root',ROOT,'--board','ts1f-r414','--arch','aarch64',*args)
if 'BUILD_RC=0' not in (WORK/'build.log').read_text(): raise SystemExit('successful ARM build required')
if ROOT.exists():raise SystemExit('application root exists; refuse to overwrite existing deployment')
LIB.mkdir(parents=True,exist_ok=True)
for name in ['phaseone_update.py','check_release.py','check_runtime.py']:
 shutil.copy2(SOURCE/'modules/updater'/name,LIB/name)
for release,viewer in [(BASELINE,BASE/'build/phaseone-viewer'),(RELEASE,WORK/'gui-build/phaseone-viewer')]:
 stage=WORK/('stage-'+release);(stage/'bin').mkdir(parents=True);(stage/'share/tools').mkdir(parents=True)
 for source,name in [(viewer,'phaseone-viewer'),(BASE/'bin/phaseone.before-local-generation','phaseone'),(SOURCE/'raw-restart-20261115/artifacts/software-models-20261117-v2/phaseone-raw','phaseone-raw'),(WORK/'wb-build/phaseone-wb','phaseone-wb')]:
  target=stage/'bin'/name;shutil.copy2(source,target);target.chmod(0o755)
 shutil.copy2(SOURCE/'tools/package_h25_iiq.py',stage/'share/tools/package_h25_iiq.py')
 (stage/'share/tools/package_h25_iiq.py').chmod(0o644)
 (stage/'share/components.json').write_text(json.dumps({'schema_version':1,'capture_gui':'legacy compatibility backend with known listen protocol','capture_raw':'independent modular RAW backend v2','wb':'Capture One9 mathematics 1.1.0','kernel_included':False,'gui_default':'paused','defaults':{'iso':50,'rearm_delay_ms':5000}},indent=2))
 package=WORK/(release+'.tar.gz');update('pack',stage,package,'--release',release);update('install',package)
check=json.dumps(['/usr/bin/python3',str(LIB/'check_runtime.py'),'{release}','--offline'])
health=json.dumps(['/usr/bin/python3',str(LIB/'check_runtime.py'),'{release}'])
update('activate',BASELINE,'--check-json',check,'--health-json',check)
backup=BASE/'backups/versioned-application-20261117';backup.mkdir(parents=True)
unit=Path('/etc/systemd/system/phaseone-ts1f.service.d/99-versioned-application.conf')
if unit.exists(): raise SystemExit('version override already exists')
shutil.copytree(unit.parent,backup/'old-dropins')
unit.write_text("""[Unit]
Requires=phaseone-update-recover.service
After=phaseone-update-recover.service
[Service]
Environment=PHASEONE_CLI=/userdata/phaseone/app/current/bin/phaseone
Environment=PHASEONE_IIQ_TOOL=/userdata/phaseone/app/current/share/tools/package_h25_iiq.py
ExecStartPre=
ExecStartPre=/usr/bin/mkdir -p /run/user/0 /userdata/phaseone/photos /userdata/phaseone/calibration
ExecStartPre=/usr/bin/chmod 700 /run/user/0
ExecStartPre=/usr/bin/python3 /userdata/phaseone/ts1f-display-config.py
ExecStart=
ExecStart=/userdata/phaseone/app/current/bin/phaseone-viewer --fullscreen --paused
ExecStartPost=
ExecStartPost=/usr/bin/python3 /userdata/phaseone/ts1f-display-ready.py --timeout 8 --settle 1
""")
shutil.copy2(SOURCE/'modules/appliance/phaseone-update-recover.service','/etc/systemd/system/phaseone-update-recover.service')
run('systemctl','daemon-reload');run('systemctl','start','phaseone-ts1f.service')
run('python3',LIB/'check_runtime.py',ROOT/'releases'/BASELINE)
update('activate',RELEASE,'--check-json',check,'--health-json',health,'--service','phaseone-ts1f.service')
update('status')
run('sync')
print('RELEASE_INSTALLED_AND_RUNNING')
