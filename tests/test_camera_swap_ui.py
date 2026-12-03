"""Run the GUI with a mock H25 followed by a LightPhase at the same FireWire node."""
import os,pathlib,subprocess,tempfile,time
viewer=pathlib.Path(os.environ.get('PHASEONE_TEST_VIEWER','build/ui-20261118/phaseone-viewer')).resolve()
backend='''#!/usr/bin/env python3
import json,os,sys,time
from pathlib import Path
root=Path(__file__).resolve().parent
switched=(root/'swap').exists()
name,guid,model=('LightPhase','BBBB',66) if switched else ('H 25','AAAA',80)
def emit(event,**data):print(json.dumps(dict(event=event,**data)),flush=True)
op=sys.argv[1]
if op=='probe':emit('probe',devices=[dict(device='/dev/fw1',model=name,model_id=model,guid=guid,serial='BB010542' if switched else 'CC001454',recognized=True,supported=True,iso_values=[50,100])])
elif op in ('recover','set-iso'):emit('complete',operation=op,guid=guid)
elif op=='listen':
    emit('armed',guid=guid)
    if not switched:
        (root/'swap').touch()
    else:
        (root/'lightphase-armed').touch()
        time.sleep(2)
'''


if __name__ == "__main__":
 with tempfile.TemporaryDirectory() as path:
  root=pathlib.Path(path)
  cli=root/'cli'
  cli.write_text(backend);cli.chmod(0o755)
  env=dict(os.environ,QT_QPA_PLATFORM='offscreen',PHASEONE_CLI=str(cli),
           PHASEONE_RECOVER_STALE='1',PHASEONE_STORAGE_HELPER='/nonexistent',
           PHASEONE_PORT_POWER_HELPER='/nonexistent',PHASEONE_SETTINGS_FILE=str(root/'settings.ini'),XDG_CONFIG_HOME=str(root/'config'))
  env.pop('PHASEONE_PHOTO_DIR',None)
  with (root/'log').open('w') as log:
   proc=subprocess.Popen([viewer,'--capture-iso','50'],env=env,stdout=log,stderr=subprocess.STDOUT)
   try:
    until=time.monotonic()+8
    while not (root/'lightphase-armed').exists() and time.monotonic()<until:time.sleep(.08)
    assert (root/'lightphase-armed').exists(),(root/'log').read_text()[-4000:]
    output=(root/'log').read_text()
    assert 'AAAA → BBBB' in output and output.count('set-iso --device')==2,output
    print('PASS H25 and LightPhase both reached armed after GUID change; one ISO preparation per back')
   finally:
    proc.terminate();proc.wait(timeout=8)
