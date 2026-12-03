#!/usr/bin/env python3
"""Run the built CLI against every native model in CRC-valid synthetic ROMs.
No FireWire device is opened: only models and inspect-rom commands are used.
"""
import argparse,json,struct,subprocess,tempfile
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('--cli',required=True);p.add_argument('--rom',required=True);p.add_argument('--report',required=True);a=p.parse_args()
cli=str(Path(a.cli).resolve())
catalog=json.loads(subprocess.check_output([cli,'models'],text=True))['factory_models']
original=list(struct.unpack('>'+str(Path(a.rom).stat().st_size//4)+'I',Path(a.rom).read_bytes()))
def crc(words):
    value=0
    for word in words:
        for nibble in reversed(range(8)):
            t=((value>>12)^(word>>(nibble*4)))&15
            value=((value<<4)^(t<<12)^(t<<5)^t)&65535
    return value
results=[]
with tempfile.TemporaryDirectory(prefix='phaseone-model-roms-')as td:
    for model in catalog:
        words=original.copy();words[23]=0x13000000|model['model_id']
        n=words[21]>>16;words[21]=(words[21]&0xffff0000)|crc(words[22:22+n])
        n=(words[0]>>16)&255;words[0]=(words[0]&0xffff0000)|crc(words[1:n+1])
        path=Path(td)/(str(model['model_id'])+'.bin');path.write_bytes(struct.pack('>'+str(len(words))+'I',*words))
        d=json.loads(subprocess.check_output([cli,'inspect-rom',str(path)],text=True))['devices'][0]
        assert d['recognized'] and d['model']==model['name'] and not d['supported']
        assert d['provider']=='phase-one-csr' and not d['iso_values']
        results.append({'model_id':model['model_id'],'model':d['model'],'passed':True})
report={'passed':True,'model_count':len(results),'physical_devices_accessed':False,'models':results}
Path(a.report).write_text(json.dumps(report,indent=2)+'\n');print(json.dumps({k:v for k,v in report.items()if k!='models'}))
