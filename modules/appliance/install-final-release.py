#!/usr/bin/env python3
import json,shutil,subprocess
from pathlib import Path
B=Path('/userdata/phaseone');W=B/'software-20261117';S=W/'source';R='2026.11.18-1'
u=['python3','/usr/local/lib/phaseone/phaseone_update.py','--root',str(B/'app'),'--board','ts1f-r414','--arch','aarch64']
def run(*args):subprocess.run([str(x) for x in args],check=True)
stage=W/('stage-'+R);stage.mkdir()
for part in ['bin','share']:shutil.copytree(B/'app/current'/part,stage/part)
shutil.copy2(W/'phaseone-raw-v4',stage/'bin/phaseone-raw');(stage/'bin/phaseone-raw').chmod(0o755)
shutil.copy2(W/'restart_render_bridge.py',stage/'share/tools/restart_render_bridge.py');(stage/'share/tools/restart_render_bridge.py').chmod(0o644)
(stage/'share/profiles').mkdir()
for name in ['H25.json','BB010542.json']:shutil.copy2(S/'profiles'/name,stage/'share/profiles'/name)
c=json.loads((stage/'share/components.json').read_text());c['capture_raw']='modular RAW backend v4; Legacy capture, Enhanced protocol/parser offline modules';c['render_bridge']='verified LP/H25 u16be to renderer input';(stage/'share/components.json').write_text(json.dumps(c,indent=2))
shutil.copy2(S/'modules/appliance/display-ready.py','/usr/local/lib/phaseone/display-ready.py')
p=Path('/etc/systemd/system/phaseone-ts1f.service.d/99-versioned-application.conf')
s=p.read_text();s=s.replace('ExecStartPre=/usr/bin/python3 /userdata/phaseone/ts1f-display-config.py','ExecStartPre=/usr/bin/python3 /usr/local/lib/phaseone/display-ready.py\nExecStartPre=/usr/bin/python3 /userdata/phaseone/ts1f-display-config.py');p.write_text(s)
run('systemctl','daemon-reload')
package=W/(R+'.tar.gz');run(*u,'pack',stage,package,'--release',R);run(*u,'install',package)
check=json.dumps(['/usr/bin/python3','/usr/local/lib/phaseone/check_runtime.py','{release}','--offline'])
health=json.dumps(['/usr/bin/python3','/usr/local/lib/phaseone/check_runtime.py','{release}'])
run(*u,'activate',R,'--check-json',check,'--health-json',health,'--service','phaseone-ts1f.service')
run('sync');run(*u,'status')
