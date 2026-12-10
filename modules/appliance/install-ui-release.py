#!/usr/bin/env python3
import argparse,json,os,re,shutil,subprocess
from tempfile import NamedTemporaryFile
from pathlib import Path
B=Path('/userdata/phaseone');W=B/'ui-20261118';R='2026.11.19-3';S=W/'source'
u=['python3','/usr/local/lib/phaseone/phaseone_update.py','--root',str(B/'app'),'--board','ts1f-r414','--arch','aarch64']
def run(*args):subprocess.run(list(map(str,args)),check=True)
parser=argparse.ArgumentParser()
parser.add_argument('--release',default=R)
parser.add_argument('--capture-backend',type=Path,help='Replace the capture CLI in this release')
parser.add_argument('--h25-packet-bytes',type=int,choices=(1024,2048,4096),
                    help='Set the H25 ISO packet length for this release')
parser.add_argument('--lightphase-packet-bytes',type=int,choices=(1024,2048),
                    help='Set the LightPhase ISO packet length for this release')
parser.add_argument('--spatial-calibration',action='append',type=Path,default=[],
                    help='Package a validated spatial calibration manifest and its cache')
parser.add_argument('--reset-internal-photos',action='store_true',
                    help='Erase all on-board photographs after installing this release')
args=parser.parse_args()
R=args.release
if not re.fullmatch(r'[0-9][0-9A-Za-z._-]{0,63}',R):
    parser.error('invalid release name')
stage=W/('stage-'+R);stage.mkdir()
for name in ('bin','lib','share'):
    source=B/'app/current'/name
    if source.is_dir():
        shutil.copytree(source,stage/name,ignore=shutil.ignore_patterns('__pycache__','*.pyc'))
shutil.copy2(W/'build/phaseone-viewer',stage/'bin/phaseone-viewer');(stage/'bin/phaseone-viewer').chmod(0o755)
shutil.copy2(W/'build/phaseone-diagnostic-report',stage/'bin/phaseone-diagnostic-report')
if (W/'build/phaseone-full-preview').is_file():
    shutil.copy2(W/'build/phaseone-full-preview',stage/'bin/phaseone-full-preview')
if args.capture_backend is not None:
    backend=stage/'bin/phaseone'
    shutil.copy2(args.capture_backend,backend)
    backend.chmod(0o755)
packet_overrides = {key: value for key, value in (
    ('PHASEONE_H25_PACKET_BYTES', args.h25_packet_bytes),
    ('PHASEONE_LIGHTPHASE_PACKET_BYTES', args.lightphase_packet_bytes),
) if value is not None}
if packet_overrides:
    env_file = stage/'share/capture-environment.conf'
    lines = env_file.read_text().splitlines() if env_file.exists() else []
    lines = [line for line in lines if line.partition('=')[0] not in packet_overrides]
    lines.extend(f'{key}={value}' for key, value in packet_overrides.items())
    env_file.write_text('\n'.join(lines) + '\n')
for filename,source in [('photo_beep.py','modules/appliance/photo_beep.py'),('mirror_capture.py','modules/storage/mirror_capture.py'),('port_power.py','modules/appliance/port_power.py'),('power-policy.py','modules/appliance/power-policy.py'),('battery_adc.py','modules/appliance/battery_adc.py'),('photo_storage.py','modules/storage/photo_storage.py'),('display-control.py','modules/appliance/display-control.py'),('settings-service.py','modules/appliance/settings-service.py')]:shutil.copy2(S/source,stage/'share/tools'/filename)
shutil.copy2(S/'tools/package_h25_iiq.py',stage/'share/tools/package_h25_iiq.py')
for name in ('album-share.py','remote_storage.py','web-control.py','wifi-portal.py'):
    shutil.copy2(S/'modules/appliance'/name,stage/'share/tools'/name)
shutil.copytree(S/'modules/appliance/web',stage/'share/tools/web',dirs_exist_ok=True)
shutil.copy2(S/'modules/appliance/board-diagnostics.py',stage/'share/tools/board-diagnostics.py')
shutil.copy2(S/'modules/appliance/wifi-time-sync.py',stage/'share/tools/wifi-time-sync.py')
for manifest in args.spatial_calibration:
    profile=json.loads(manifest.read_text())
    digest=profile['calibration_sha256']
    cache=profile['cache_file']
    if not re.fullmatch(r'[0-9a-f]{64}',digest) or Path(cache).name!=cache or cache in ('.','..','manifest.json'):
        raise ValueError('invalid spatial calibration manifest identity or filename')
    target=stage/'share/calibration'/digest
    target.mkdir(parents=True,exist_ok=True)
    shutil.copy2(manifest.parent/cache,target/cache)
    shutil.copy2(manifest,target/'manifest.json')
c=json.loads((stage/'share/components.json').read_text());c['ui']='six capsules; animated touch settings, themes and developer overlay';c['settings']='NetworkManager Wi-Fi; board and back identity; RAW JPEG or embedded preview';c['storage']='isolated FAT32 photo volume; consent-driven read-only USB';(stage/'share/components.json').write_text(json.dumps(c,indent=2))
package=W/(R+'.tar.gz');run(*u,'pack',stage,package,'--release',R);run(*u,'install',package)
check=json.dumps(['/usr/bin/python3','/usr/local/lib/phaseone/check_runtime.py','{release}','--offline']);health=json.dumps(['/usr/bin/python3','/usr/local/lib/phaseone/check_runtime.py','{release}'])
drop=Path('/etc/systemd/system/phaseone-ts1f.service.d/100-photo-volume.conf')
settings=drop.read_text()
bytecode_setting='Environment=PYTHONDONTWRITEBYTECODE=1'
if bytecode_setting not in settings.splitlines():
    settings+=bytecode_setting+'\n'
for name,value in [('PHASEONE_STORAGE_HELPER','photo_storage.py'),('PHASEONE_DISPLAY_HELPER','display-control.py')]:
    line='Environment='+name+'=/userdata/phaseone/app/current/share/tools/'+value
    if line not in settings:settings+=line+'\n'
telemetry_lines=(
    'Environment=PHASEONE_APPLIANCE_MANAGED=1',
    'ExecStartPre=-/usr/bin/python3 /userdata/phaseone/app/current/share/tools/battery_adc.py --configure',
)
for line in telemetry_lines:
    settings=settings.replace(line+'\n','')
drop.with_name('99-versioned-battery-telemetry.conf').write_text(
    '[Service]\n'+'\n'.join(telemetry_lines)+'\n')
drop.with_name('95-hardware-graphics.conf').write_text(
    '[Service]\n'
    'Environment=PHASEONE_C1_GPU_CURVE=1\n'
    'Environment=PHASEONE_C1_GPU_ICC=1\n'
    'Environment=PHASEONE_GPU_UI=1\n')
if packet_overrides:
    line='EnvironmentFile=-/userdata/phaseone/app/current/share/capture-environment.conf'
    if line not in settings:settings+=line+'\n'
drop.write_text(settings)
run('systemctl','daemon-reload')
run(*u,'activate',R,'--check-json',check,'--health-json',health,'--service','phaseone-ts1f.service')
run('install','-m','0644',S/'deploy/ts1f/phaseone-wifi-time-sync.service','/etc/systemd/system/phaseone-wifi-time-sync.service')
run('install','-D','-m','0755',S/'deploy/ts1f/70-phaseone-wifi-time-sync','/etc/NetworkManager/dispatcher.d/no-wait.d/70-phaseone-wifi-time-sync')
run('install','-D','-m','0644',S/'deploy/ts1f/ntpsec.service.d/70-phaseone-auto-time.conf',
    '/etc/systemd/system/ntpsec.service.d/70-phaseone-auto-time.conf')
run('systemctl','daemon-reload')
run('systemctl','--no-block','start','phaseone-wifi-time-sync.service')
# Early boot must also know about the new image size and 4 GiB floor.
storage_helper=Path('/usr/local/lib/phaseone/photo_storage.py')
new_storage=B/'app/current/share/tools/photo_storage.py'
with NamedTemporaryFile(dir=storage_helper.parent,delete=False) as temporary:
    path=Path(temporary.name)
try:
    shutil.copy2(new_storage,path)
    os.replace(path,storage_helper)
finally:
    path.unlink(missing_ok=True)
if args.reset_internal_photos:
    run('systemctl','stop','phaseone-ts1f.service','phaseone-photo-storage.service')
    try:
        run('python3',storage_helper,'reset-internal')
        run('systemctl','start','phaseone-photo-storage.service')
    finally:
        run('systemctl','start','phaseone-ts1f.service')
run('sync')
run(*u,'status')
