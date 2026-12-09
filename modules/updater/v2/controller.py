#!/usr/bin/python3
"""Host-only display/transaction gates. No networking settings, no clock changes, no persistent timer."""
import contextlib, fcntl, hashlib, json, os, re, select, signal, stat, subprocess, sys, time, uuid
from pathlib import Path as P
HERE=P(__file__).resolve().parent
sys.path.insert(0,str(HERE))
import engine,policy,photo_storage
A=P('/userdata/phaseone/app'); OUT=P('/run/phaseone-update-v2'); TRUST=P('/etc/phaseone/update-v2/trusted-releases.json')
REG=re.compile('[0-9a-f]{64}'); UNIT='phaseone-ts1f.service'
def require(v,s):
 if not v:raise RuntimeError(s)
def trusted_path(path,file=True):
 for q in list(reversed(path.parents))+[path]:
  st=q.lstat();require(st.st_uid==0 and not st.st_mode&0o022 and not q.is_symlink() and (stat.S_ISDIR(st.st_mode) if q!=path or not file else stat.S_ISREG(st.st_mode)), 'unsafe trusted path: '+str(q))
def pins():
 trusted_path(TRUST); require(TRUST.stat().st_size<65536,'oversized manifest registry')
 data=json.loads(TRUST.read_text());require(isinstance(data,dict) and all(engine.ID.fullmatch(k) and isinstance(v,str) and REG.fullmatch(v) for k,v in data.items()),'invalid manifest registry');return data
def pin(release):
 engine.token(release); q=A/'releases'/release/'manifest.json';trusted_path(q)
 require(q.stat().st_size<=engine.MAX_MANIFEST and pins().get(release)==engine.digest(q),'release is not independently approved: '+release)
def run(*s,environment=None):return subprocess.run(s,check=True,text=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=25,env=environment).stdout.strip()
def require_out():
 OUT.mkdir(exist_ok=True,mode=0o700);trusted_path(OUT,False)
def save(k,v):
 require_out();engine.atomic_json(OUT/k,v)
last_status=[-1.,-1]
def status(pct,msg):
 now=time.monotonic(); level=max(0,min(100,int(pct)))
 if 0<level<100 and now-last_status[0]<.25 and level==last_status[1]:return
 last_status[:]=[now,level]
 # Replaced per update; only trivial, size bounded public strings; no photo data.
 value=dict(progress=max(0,min(100,int(pct))),message=str(msg)[:160],monotonic=time.monotonic())
 save('status.json',value)
 token=os.environ.get('PHASEONE_UPDATE_RUN_ID','')
 if re.fullmatch('[a-f0-9]{32}',token):save('progress-'+token+'.json',value)
def read(k):return json.loads((OUT/k).read_text())
def check_hardware():
 pid=int(run('systemctl','show',UNIT,'-p','MainPID','--value'))
 require(pid>1,'viewer inactive');proc=P('/proc')/str(pid)
 require(os.path.samestat((proc/'exe').stat(),(A/'current/bin/phaseone-viewer').stat()),'running viewer is not the current binary')
 require(b'--paused' in (proc/'cmdline').read_bytes().split(b'\0'),'viewer was not launched paused')
 require('/dev/mali0' in (proc/'maps').read_text(),'Mali device not mapped by viewer')
 env=dict(os.environ,DISPLAY=':0',XAUTHORITY='/var/run/lightdm/root/:0')
 xr=run('xrandr','--current',environment=env)
 require(re.search(r'^DSI-1 connected primary 1920x1080\+0\+0 left ',xr,re.M) and re.search(r'^\s+1080x1920\s+54\.44\*',xr,re.M),'DSI rotation or mode changed')
 require(run('systemctl','is-active','lightdm.service')=='active','LightDM is not active')
 devices=list(P('/sys/class/udc').glob('*/state'));require(devices and all(i.read_text().strip()=='configured' for i in devices),'OTG is not configured')
 drm=P('/sys/class/drm/card0-HDMI-A-1/status').read_text().strip(); h=json.loads(P('/run/phaseone-hdmi.json').read_text());require(drm in ('connected','disconnected') and not h.get('pending'),'HDMI state unsettled')
 policy.check()
 return dict(hdmi=drm,approved=h.get('approved'),sink=h.get('sink'))
def quiet():
 require(not photo_storage.writers_running() and not photo_storage.export_pending(),'capture/save/USB export active')
 sh=P('/run/phaseone-web-shares')
 if sh.exists():
  for x in sh.iterdir():
   require(x.is_file() and not x.is_symlink() and x.stat().st_size<1024*1024,'unknown share state')
   require(float(json.loads(x.read_text())['until'])<=time.monotonic(),'photo sharing session active')
 # Conservative: any established remote socket may be an active control/download session.
 for name in ('tcp','tcp6'):
  for line in (P('/proc/net')/name).read_text().splitlines()[1:]:
   f=line.split()
   if f[3]=='01':
    remote=f[2].split(':')[0]
    require(remote in ('0100007F','00000000000000000000000001000000'),'remote connection active; retry when quiet')
 events=list(P('/dev/input').glob('event*'));require(events,'input devices not observable')
 with contextlib.ExitStack() as stack:
  poll=select.poll()
  for device in events:
   fd=os.open(device,os.O_RDONLY|os.O_NONBLOCK);stack.callback(os.close,fd);poll.register(fd,select.POLLIN)
  require(not poll.poll(850),'local input in use')
def guard(r):
 pin(r); require(os.statvfs(A).f_bavail*os.statvfs(A).f_frsize>=4*1024**3,'after staging <4 GiB free')
 current=policy.rev('current');pin(current)
 old=policy.rev('previous') if os.path.lexists(A/'previous') else None
 if old is not None:pin(old)
 h=check_hardware();quiet()
 require(not (A/'transaction.json').exists(),'pending transaction')
 save('baseline.json',dict(**h,old=current,previous=old,next=r))
def health(r):
 require(r==policy.rev('current'),'wrong running release');pin(r)
 before=read('baseline.json'); after=check_hardware()
 require(all(before.get(k)==v for k,v in after.items()),'HDMI state changed across activation')
def arm(r):
 token=uuid.uuid4().hex; name='phaseone-upd-rollback-'+token; b=read('baseline.json')
 require(r==b['next'],'guard generation changed')
 save('watch.json',dict(token=token,new=r,old=b['old'],previous=b['previous']))
 run('systemd-run','--quiet','--unit='+name,'--on-active=150s','--timer-property=AccuracySec=1s','/usr/bin/python3','-I','-B',str(HERE/'controller.py'),'watch',token)
 require(run('systemctl','is-active',name+'.timer')=='active','rollback timer not armed')
def disarm():
 try:w=read('watch.json')
 except FileNotFoundError:return
 require(re.fullmatch('[a-f0-9]{32}',w['token']),'unknown timer')
 # Journal has already been durably removed: a surviving delayed watchdog is harmless.
 try:run('systemctl','stop','phaseone-upd-rollback-'+w['token']+'.timer')
 except (OSError,subprocess.SubprocessError):pass
 (OUT/'watch.json').unlink(missing_ok=True)
def watch(t):
 path=A/'transaction.json'
 if not path.exists() or not (OUT/'watch.json').exists():return
 w=read('watch.json')
 if t!=w['token']:return
 store=engine.Store(A,'ts1f-r414','aarch64')
 for i in range(15):
  try:
   with store.lock():
    if not path.exists():return
    tx=json.loads(path.read_text());require(all(w[k]==tx[k] for k in ('old','previous','new')),'different update transaction')
    store.recover();status(0,'更新已回退');return
  except BlockingIOError:time.sleep(1)
  except engine.UpdateError as ex:
   if 'another update is active' not in str(ex):raise
   time.sleep(1)
 raise RuntimeError('transaction owner did not exit; do not overwrite concurrent state')
def main():
 trusted_path(HERE,False)
 act=sys.argv[1]
 if act=='boot':policy.reconcile()
 elif act=='sync':policy.restart_if_needed()
 elif act=='verify':policy.check()
 elif act=='pin':pin(sys.argv[2])
 elif act=='guard':guard(sys.argv[2])
 elif act=='health':health(sys.argv[2])
 elif act=='arm':arm(sys.argv[2])
 elif act=='watch':watch(sys.argv[2])
 elif act=='disarm':disarm()
 else:raise SystemExit('bad action')
if __name__=='__main__':main()
