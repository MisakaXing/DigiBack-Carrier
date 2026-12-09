#!/usr/bin/python3
import sys,os
from pathlib import Path
def main():
 root=Path(__file__).resolve().parent
 if root!=Path('/opt/phaseone/update-v2'):raise SystemExit('unexpected host path')
 sys.path.insert(0,str(root))
 # Package and removable paths are data only; current working directory is not on sys.path.
 import application,engine
 for i,arg in enumerate(sys.argv[1:],1):
  if arg=='--root' or arg.startswith('--root='):
   value=sys.argv[i+1] if arg=='--root' and i+1<len(sys.argv) else arg.partition('=')[2]
   if value!=str(engine.MANAGED_APP): raise SystemExit('unexpected managed root')
 if len(sys.argv)>1 and sys.argv[1] in ('pack-bin','verify-sd','apply-sd','verify-file','apply-file','work-sd','work-file','rollback-info','apply-rollback','work-rollback'):
  if sys.argv[1]=='pack-bin':sys.argv[1]='pack'
  return application.main()
 return engine.main()
if __name__=='__main__':sys.exit(main())
