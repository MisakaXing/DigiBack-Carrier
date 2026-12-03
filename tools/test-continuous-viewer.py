#!/usr/bin/env python3
"""Integration smoke test: independent listener feeds a GPU render queue.
Run on a development machine with working Qt GPU, using --self-test fixtures.
No hardware registers are accessed; the fake backend is confined to a temp dir.
"""
import argparse,json,os,signal,subprocess,tempfile,time
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('--viewer',required=True);p.add_argument('--fixture-dir',required=True);p.add_argument('--report',required=True);a=p.parse_args()
viewer=str(Path(a.viewer).resolve());fixture=Path(a.fixture_dir).resolve();report=Path(a.report)
with tempfile.TemporaryDirectory(prefix='phaseone-ui-stream-') as temp:
 root=Path(temp);frames=[]
 source=json.loads((fixture/'case0.json').read_text())
 for n in range(4):
  folder=root/f'frame-{n}';folder.mkdir();(folder/'raw.bin').symlink_to(fixture/'case0.bin');meta=dict(source,raw_file='raw.bin',model='LightPhase');(folder/'meta.json').write_text(json.dumps(meta));frames.append(str(folder/'meta.json'))
 backend=root/'backend.py';backend.write_text('''#!/usr/bin/env python3
import json,sys,time,signal,os
from pathlib import Path
root=Path(__file__).parent
frames=json.loads((root/'frames.json').read_text())
def emit(v):print(json.dumps(v),flush=True)
def stop(*args):emit({'event':'stopped','cleanup_ok':True});sys.exit(0)
signal.signal(signal.SIGTERM,stop)
if sys.argv[1]=='probe':
 emit({'event':'probe','devices':[{'device':'mock/fw1','model':'LightPhase','serial':'TEST','guid':'test-guid','supported':True,'recognized':True,'iso_values':[50,100],'capabilities':{'base_iso':50,'gain_word':1}}]})
elif sys.argv[1]=='set-iso':
 emit({'event':'complete','operation':'set-iso','iso':int(sys.argv[sys.argv.index('--iso')+1]),'gain_readback':0 if sys.argv[sys.argv.index('--iso')+1]=='50' else 1})
elif sys.argv[1]=='listen':
 (root/'receiver.pid').write_text(str(os.getpid()));emit({'event':'armed','continuous':True})
 for n,m in enumerate(frames):emit({'event':'receiving','sequence':n+1});emit({'event':'frame_complete','sequence':n+1,'meta':m,'receiver_still_armed':True})
 while True:time.sleep(.05)
else:sys.exit(2)
''');backend.chmod(0o755);(root/'frames.json').write_text(json.dumps(frames));log=root/'viewer.log'
 env=dict(os.environ,PHASEONE_CLI=str(backend),PHASEONE_SETTINGS_FILE=str(root/'settings.ini'))
 with log.open('wb') as output:
  proc=subprocess.Popen([viewer,'--capture-iso','100'],env=env,stdout=output,stderr=output,start_new_session=True)
  try:
   deadline=time.monotonic()+30
   while time.monotonic()<deadline:
    text=log.read_text(errors='replace')
    if text.count('"event":"render_complete"')==4:break
    if proc.poll() is not None:raise RuntimeError('viewer exited: '+text[-1000:])
    time.sleep(.1)
   else:raise RuntimeError('render queue did not drain: '+text[-1500:])
   receiver_pid=int((root/'receiver.pid').read_text());os.kill(receiver_pid,0)
   assert text.index('"sequence": 4')<text.index('"event":"render_complete"'),text
   assert all((Path(m).parent/'developed.jpg').is_file() for m in frames)
   result={'test':'continuous-ui-pipeline','passed':True,'frames':4,'receiver_alive_after_all_renders':True,'four_frames_enqueued_before_first_render_completed':True}
   report.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result))
  finally:
   try:os.killpg(proc.pid,signal.SIGTERM)
   except ProcessLookupError:pass
   proc.wait(timeout=10)
