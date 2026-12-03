#!/usr/bin/env python3
import subprocess,json
from pathlib import Path
u=['python3','/usr/local/lib/phaseone/phaseone_update.py','--root','/userdata/phaseone/app','--board','ts1f-r414','--arch','aarch64']
check=json.dumps(['/usr/bin/python3','/usr/local/lib/phaseone/check_runtime.py','{release}','--offline'])
health=json.dumps(['/usr/bin/python3','/usr/local/lib/phaseone/check_runtime.py','{release}'])
def call(*args,fail=False):
 r=subprocess.run(u+list(args),text=True,capture_output=True);print(r.stdout,flush=True);print(r.stderr,flush=True)
 if (r.returncode!=0)!=fail:raise RuntimeError('unexpected return status')
 return r
call('activate','2026.11.17-baseline','--check-json',check,'--health-json','["/usr/bin/false"]','--service','phaseone-ts1f.service',fail=True)
s=json.loads(call('status').stdout)['result']
if s['active']!='2026.11.17-1' or s['pending_transaction']:raise RuntimeError('automatic rollback failed')
call('rollback','--check-json',check,'--health-json',health,'--service','phaseone-ts1f.service')
call('activate','2026.11.17-1','--check-json',check,'--health-json',health,'--service','phaseone-ts1f.service')
print('BOARD_AUTOMATIC_AND_MANUAL_ROLLBACK_PASSED')
