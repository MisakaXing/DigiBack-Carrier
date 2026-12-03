#!/usr/bin/env python3
"""Repack the eight installed desktop packages before an explicitly scoped removal.
Does not remove packages or alter system configuration.
"""
from pathlib import Path
import os,shutil,subprocess,json,hashlib
PACKAGES=['light-locker','task-xfce-desktop','xfce4','thunar','xfce4-panel','xfce4-session','xfdesktop4','xfwm4']
ROOT=Path('/userdata/phaseone/backups/desktop-packages-20261117')
if ROOT.exists():raise SystemExit('backup exists')
ROOT.mkdir(parents=True)
results=[]
for pkg in PACKAGES:
 status=subprocess.check_output(['dpkg-query','-s',pkg],text=True)
 (ROOT/(pkg+'.status')).write_text(status)
 stage=ROOT/(pkg+'.root');(stage/'DEBIAN').mkdir(parents=True)
 skip=False;control=[]
 for line in status.splitlines():
  if line and not line[0].isspace():skip=line.split(':',1)[0] in ['Status','Conffiles','Config-Version','Triggers-Pending','Triggers-Awaited']
  if not skip:control.append(line)
 (stage/'DEBIAN/control').write_text('\n'.join(control)+'\n')
 files=subprocess.check_output(['dpkg-query','-L',pkg],text=True).splitlines()
 for name in files:
  if not name.startswith('/') or name in ['/','/.']:continue
  src=Path(name);dst=stage/name.lstrip('/')
  if src.is_symlink():
   dst.parent.mkdir(parents=True,exist_ok=True);dst.symlink_to(os.readlink(src))
  elif src.is_dir():dst.mkdir(parents=True,exist_ok=True)
  elif src.is_file():dst.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(src,dst)
 for suffix in ['preinst','postinst','prerm','postrm','conffiles','triggers']:
  src=Path('/var/lib/dpkg/info')/(pkg+'.'+suffix)
  if src.exists():shutil.copy2(src,stage/'DEBIAN'/suffix)
 deb=ROOT/(pkg+'.deb')
 subprocess.run(['dpkg-deb','--build','--root-owner-group',str(stage),str(deb)],check=True)
 subprocess.run(['dpkg-deb','--info',str(deb)],stdout=subprocess.DEVNULL,check=True)
 results.append({'package':pkg,'bytes':deb.stat().st_size,'sha256':hashlib.sha256(deb.read_bytes()).hexdigest()})
 shutil.rmtree(stage)
(ROOT/'manifest.json').write_text(json.dumps(results,indent=2));print(json.dumps(results))
