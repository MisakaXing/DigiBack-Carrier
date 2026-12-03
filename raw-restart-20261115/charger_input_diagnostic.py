import subprocess,time,json
from pathlib import Path
out=Path('/userdata/phaseone/raw-restart-20261115/charger-noise-diagnostic.json')
assert not out.exists()
events=[]
def xfer(args):
 for k in range(4):
  r=subprocess.run(['i2ctransfer','-y','5']+args,capture_output=True,text=True,timeout=3)
  events.append({'args':args,'rc':r.returncode,'out':r.stdout.strip(),'err':r.stderr.strip()})
  if not r.returncode:return [int(x,16) for x in r.stdout.split()]
  time.sleep(.1)
 raise RuntimeError('I2C failed')
def rd(a):return xfer(['w1@0x6b',hex(a),'r1'])[0]
def wr(a,v):xfer(['w2@0x6b',hex(a),hex(v)])
def word(a):return (rd(a)<<8)|rd(a+1)
result={};oldadc=None
try:
 assert rd(0x48)==8 and rd(0x48)==8,'unstable part id'
 result['before']={hex(a):rd(a) for a in [0,1,2,3,4,6,7,10,16,20,27,28,32,33,46]}
 # Lower current limit to 800mA: high byte first so interim limit cannot exceed original.
 wr(6,0);wr(7,80)
 assert word(6)==80,'input current readback mismatch'
 result['input_limit_mA']=800
 oldadc=rd(0x2e)
 wr(0x2e,0xc0) # one-shot 15-bit conversion; do not alter channel masks or charge settings
 for _ in range(30):
  time.sleep(.1)
  if rd(0x2e)&0x80==0:break
 else:raise RuntimeError('ADC did not finish')
 result['adc_raw']={hex(a):word(a) for a in [0x31,0x33,0x35,0x37,0x39,0x3b,0x3d,0x41]}
 result['after']={hex(a):rd(a) for a in [6,7,27,28,32,33]}
except Exception as e:result['error']=str(e)
finally:
 if oldadc is not None:
  try:wr(0x2e,oldadc);result['adc_restored']=rd(0x2e)==oldadc
  except Exception as e:result['adc_restore_error']=str(e)
 result['events']=events
 out.write_text(json.dumps(result,indent=2))
 print(json.dumps({k:v for k,v in result.items() if k!='events'},indent=2))
