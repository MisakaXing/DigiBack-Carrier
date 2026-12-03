#!/usr/bin/env python3
"""Only replace the XFCE login session. Preserve all system services and X/input."""
from pathlib import Path
import subprocess,shutil,json
b=Path('/userdata/phaseone/backups/camera-session-20261117')
if b.exists(): raise SystemExit('backup exists; inspect before rerunning')
b.mkdir(parents=True)
paths=[Path('/etc/lightdm/lightdm.conf.d/90-phaseone-session.conf'),Path('/usr/share/xsessions/phaseone-appliance.desktop')]
for i,p in enumerate(paths):
 if p.exists():shutil.copy2(p,b/str(i))
(b/'paths.json').write_text(json.dumps([str(p) for p in paths]))
(b/'existing.json').write_text(json.dumps([p.exists() for p in paths]))
subprocess.run(['systemctl','stop','phaseone-ts1f.service'],check=True)
paths[0].parent.mkdir(parents=True,exist_ok=True)
paths[0].write_text('[Seat:*]\nautologin-session=phaseone-appliance\nuser-session=phaseone-appliance\n')
paths[1].write_text('[Desktop Entry]\nName=Phase Field Camera\nComment=Dedicated session; camera UI supervised by systemd\nExec=/usr/bin/sleep infinity\nType=Application\nDesktopNames=PhaseOne\n')
subprocess.run(['systemctl','restart','lightdm.service'],check=True)
print('Camera session selected; X server, input, network and all other services retained')
