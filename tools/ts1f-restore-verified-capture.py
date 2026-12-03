#!/usr/bin/env python3
"""Restore the hash-bound four-frame capture core, keeping current Qt renderer.

Board-only; requires receivers stopped and the original GUID driver already
loaded by a normal boot. No hot module operation and no firmware/EEPROM writes.
"""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import tarfile
import tempfile

base=Path('/userdata/phaseone')
old=base/'bin/phaseone.before-local-generation'
driver=Path('/lib/modules/6.1.141/extra/firewire-ohci.ko')
gate=Path('/etc/systemd/system/phaseone-ts1f.service.d/99-single-fill-host-only.conf')
profile=gate.with_name('50-verified-capture-baseline.conf')
dest=base/'backups/verified-capture-20261115'
expected_cli='6c0aa92a2ef61e9721b7e96e48d7da50e64be4afc28ec264b9f8fd60a2a3ac0e'
expected_driver='c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
assert os.uname().release=='6.1.141'
assert sha(old)==expected_cli and sha(driver)==expected_driver
assert not Path('/sys/module/firewire_ohci/parameters/scbf').exists(), 'Reboot into original GUID module first'
assert not Path('/sys/module/firewire_ohci/parameters/rx_snapshot').exists(), 'Diagnostic module is still loaded'
assert subprocess.check_output(['systemctl','show','phaseone-ts1f.service','-p','ActiveState','--value'],text=True).strip()=='inactive'
for p in Path('/proc').glob('[0-9]*/cmdline'):
    try:argv=p.read_bytes().split(b'\0')
    except (FileNotFoundError,PermissionError):continue
    assert not (argv and b'phaseone' in argv[0] and b'listen' in argv), 'Receiver is still running'
assert gate.is_file() and not profile.exists() and not dest.exists()
assert '/run/phaseone-single-fill-host-accepted' in gate.read_text()
for name in ['single-fill','payload-snapshot','rx-snapshot','guid']:
    assert not (base/(name+'-trial.pending.json')).exists(), 'Unfinished trial: '+name

dest.mkdir(parents=True,exist_ok=False)
state={'boot_id':Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
       'known_success_frames':[15815,15816,15817,15818],
       'capture_cli':str(old),'capture_cli_sha256':sha(old),
       'disk_guid_module_sha256':sha(driver),
       'current_default_cli_retained_sha256':sha(base/'bin/phaseone'),
       'qt_retained_sha256':sha(base/'build/phaseone-viewer'),
       'debug_before':Path('/sys/module/firewire_ohci/parameters/debug').read_text().strip(),
       'service_before':subprocess.check_output(['systemctl','cat','phaseone-ts1f.service'],text=True),
       'scope':'Restore exact successful capture executable and stock PPB mode; current low-memory Qt retained; physical reception unverified'}
(dest/'before.json').write_text(json.dumps(state,indent=2)+'\n')
shutil.copy2(gate,dest/gate.name)
shutil.copy2(old,dest/'phaseone.verified-6c0')
shutil.copy2(driver,dest/'firewire-ohci.verified-c928.ko')
content=b'''[Service]
# Exact capture CLI that received four complete LightPhase frames 15815..15818.
Environment=PHASEONE_CLI=/userdata/phaseone/bin/phaseone.before-local-generation
Environment=PHASEONE_REARM_DELAY_MS=5000
UnsetEnvironment=PHASEONE_SCBF_DIAGNOSTIC_DIR PHASEONE_MC_DIAGNOSTIC_DIR PHASEONE_RX_CONTEXT_REUSE PHASEONE_ISO_POLL_COMPLETIONS PHASEONE_CAPTURE_TRACE_SIGNALS
ExecStart=
ExecStart=/userdata/phaseone/build/phaseone-viewer --fullscreen --capture-iso 50
'''
fd,temporary=tempfile.mkstemp(prefix='.verified-',dir=profile.parent)
try:
    with os.fdopen(fd,'wb') as f:f.write(content);f.flush();os.fsync(f.fileno())
    os.chmod(temporary,0o644);os.replace(temporary,profile)
finally:Path(temporary).unlink(missing_ok=True)
gate.unlink()
# Both one-shot trials have already restored their original disk modules.
for unit in ['phaseone-single-fill-rollback.service','phaseone-payload-snapshot-rollback.service']:
    subprocess.run(['systemctl','disable',unit],check=True)
Path('/sys/module/firewire_ohci/parameters/debug').write_text('3')
subprocess.run(['systemctl','daemon-reload'],check=True)
effective=subprocess.check_output(['systemctl','show','phaseone-ts1f.service','-p','ExecStart','-p','Environment','-p','UnsetEnvironment','-p','Conditions','-p','DropInPaths'],text=True)
assert 'PHASEONE_CLI='+str(old) in effective and '--capture-iso 50' in effective
assert '--paused' not in effective and '99-single-fill-host-only' not in effective
state.update(effective_service=effective,debug_after='3',applied=True,started=False,
             cli_file_replaced=False,driver_hot_replaced=False)
(dest/'applied.json').write_text(json.dumps(state,indent=2)+'\n')
archive=base/'verified-capture-baseline-20261115.tar.gz'
assert not archive.exists()
with tarfile.open(archive,'w:gz') as t:t.add(dest,arcname='verified-capture-baseline')
os.sync()
print(json.dumps({'applied':True,'started':False,'backup':str(dest),'archive':str(archive),
                  'archive_bytes':archive.stat().st_size,'archive_sha256':sha(archive),
                  'effective_service':effective},indent=2))
