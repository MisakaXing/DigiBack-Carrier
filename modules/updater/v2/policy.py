#!/usr/bin/python3
"""DigiBack R23 display-policy gate. SETUP/ACTIVATION ARE DELIBERATELY EXTERNAL.
systemd LightDM ExecStartPre: recover (pending transactions -> known-good links) then sync.
Normal updater start boundary, outside service transaction: restart-if-needed.
Viewer ExecStartPre: verify only; never restart services there.
"""
import os, sys, json, hashlib, subprocess, tempfile, re, time
from pathlib import Path as P
A=P('/userdata/phaseone/app'); E=P('/etc/X11/xorg.conf.d/20-modesetting.conf')
D=P('/usr/lib/xorg/modules/drivers/modesetting_drv.so')
R='2026.12.08-25'; OLD='2026.12.08-22'; PREV='2026.12.08-21'
V='72be5aca6ec680157f6d90142013fefafeb09d1632912a200f7b637ef4d01aa7'; OV='e038a17bca1bdd7e40ccc7817ea5eac382d7cae613557a8225e3438d6f1ea54f'
O='ac4d85ee3a54306a3d5e9f5076bd1b5f6d94703d156f0900f64d3004cfcde2db'; N='4557500961ced02785b2068dbccf6847a0dbaf0ca08cf8058923fab1ca68d61b'; DR='26c6ad3054018ee461792d2f4b19e5824c3a33a6d86ce66718b9732f5882d3ae'
PEND=A/'.r23-display-pending'; RUN=P('/run/phaseone-r23-display'); SNAP=RUN/'dropin.conf'
pol=dict(schema_version=1,release=R,backend='xorg-modesetting',option='FlipFB',mode='none',default_mode='always',driver_sha256=DR,original_sha256=O,override_sha256=N)
def ok(v,msg):
 if not v: raise RuntimeError(msg)
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def cmd(*s): return subprocess.run(s,check=True,timeout=30,stdout=subprocess.PIPE,text=True).stdout.strip()
def syncdir(d):
 f=os.open(d,os.O_DIRECTORY);os.fsync(f);os.close(f)
def write(p,s):
 with tempfile.NamedTemporaryFile(dir=p.parent,delete=False) as f: f.write(s);f.flush();os.fsync(f.fileno())
 os.replace(f.name,p);syncdir(p.parent)
def rev(which):
 p=(A/which).resolve(strict=True);ok((A/which).is_symlink() and p.parent==(A/'releases').resolve(),'untrusted release path');return p.name
def mode():
 if rev('current')!=R:return 'always'
 p=A/'releases'/R
 import controller
 controller.pin(R)
 for target,h in [(p/'share/display-policy.json','7915ccc0c425a5f0b26db2b6390da96ad2d63089a2eba15dd8c373d205c0d9c0'),(p/'bin/phaseone-viewer',V),(p/'share/20-modesetting.conf',N)]:
  ok(p.resolve() in target.resolve().parents and sha(target)==h,'unexpected candidate payload '+str(target))
 ok(json.loads((p/'share/display-policy.json').read_text())==pol and sha(D)==DR,'unknown policy/driver')
 return 'none'
def mounted():
 return any(row.split()[4]==str(E) for row in P('/proc/self/mountinfo').read_text().splitlines())
def ours():
 return mounted() and SNAP.is_file() and os.path.samestat(E.stat(),SNAP.stat()) and sha(E)==N
def verify():
 m=mode();ok((ours() if m=='none' else not mounted() and sha(E)==O),'Xorg config does not match '+m)
 return m
def reconcile():
 ok(os.readlink('/proc/self/ns/mnt')==os.readlink('/proc/1/ns/mnt'),'must run in host mount namespace')
 m=mode()
 if mounted():
  ok(ours(),'foreign mount, refusing to unmount')
  if m=='none':return
  cmd('umount',str(E))
 ok(sha(E)==O,'stock file changed; not replacing vendor file')
 if m=='none':
  RUN.mkdir(mode=0o700,exist_ok=True);ok(not RUN.is_symlink() and RUN.stat().st_uid==0 and RUN.stat().st_mode&0o022==0,'untrusted run dir')
  write(SNAP,(A/'releases'/R/'share/20-modesetting.conf').read_bytes())
  cmd('mount','--bind',str(SNAP),str(E))
 verify()
def live():
 # Existing Xorg log must be owned by the running :0 Xorg (avoid stale log).
 log=P('/var/log/Xorg.0.log')
 if not log.is_file():return None
 stat=log.stat(); owner=False
 for proc in P('/proc').glob('[0-9]*'):
  try:
   if (proc/'comm').read_text().strip()!='Xorg':continue
   if not any(os.path.samestat(stat,fd.stat()) for fd in (proc/'fd').iterdir()):continue
   owner=True;break
  except (OSError,ValueError):continue
 if not owner:return None
 txt=log.read_text(errors='replace')
 opts=re.findall(r'(?im)modeset\(0\):\s+Option\s+"FlipFB"\s+"(none|always)"',txt)
 reports=re.findall(r'(?im)modeset\(0\):\s+FlipFB:\s*([a-z]+)\b',txt)
 if not opts:return None
 option=opts[-1].lower()
 if reports and reports[-1].lower()!=option:return None
 # This driver emits the Option line but NO secondary informational line for None.
 return option
def restart_if_needed():
 m=mode()
 try: disk=verify()==m
 except RuntimeError: disk=False
 if disk and live()==m:return
 reconcile()
 # Called only by stock updater with application stopped; never from systemd viewer hook.
 cmd('systemctl','restart','lightdm.service')
 limit=time.monotonic()+12
 while time.monotonic()<limit:
  if live()==m and P('/tmp/.X11-unix/X0').is_socket():return
  time.sleep(.2)
 raise RuntimeError('Xorg did not report desired '+m)
def boot():reconcile()
def check():ok(verify()==live(),'active Xorg does not match current release')
if __name__=='__main__':
 {'boot':boot,'verify':check,'restart-if-needed':restart_if_needed}[sys.argv[1]]()
