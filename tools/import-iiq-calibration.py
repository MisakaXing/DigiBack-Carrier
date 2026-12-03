#!/usr/bin/env python3
"""Import a Phase One IIQ's per-body calibration without changing RAW pixels.
CFA must be supplied from verified model/file decoding; never infer it from SN.
"""
import argparse, hashlib, json, re, struct
from pathlib import Path

def extract(path, cfa, model_id=None):
    data=path.read_bytes()
    if data[:4]!=b'II*\0' or data[8:16]!=b'IIIICwaR':
        raise ValueError('Supported input is little-endian Phase One IIQ; Leaf/other containers require their own parser')
    directory=8+struct.unpack_from('<I',data,16)[0]
    def unpack(fmt, offset):
        size=struct.calcsize(fmt)
        if offset<0 or offset+size>len(data):raise ValueError('IIQ directory outside file')
        return struct.unpack_from(fmt,data,offset)
    count=unpack('<I',directory)[0]
    if count>65536:raise ValueError('Excessive IIQ tag count')
    tags={}
    for i in range(count):
        tag,kind,size,value=unpack('<4I',directory+8+i*16)
        if size>4:
            offset=8+value
            if offset+size>len(data):raise ValueError('IIQ payload outside file')
            value=data[offset:offset+size]
        if tag in tags and tag in (0x102,0x108,0x109,0x110):raise ValueError('Duplicate required outer IIQ tag')
        tags[tag]=(size,value)
    serial=tags[0x102][1].split(b'\0')[0].decode('ascii')
    if not re.fullmatch(r'[A-Za-z0-9_-]{1,64}',serial):raise ValueError('Invalid camera serial')
    width,height=tags[0x108][1],tags[0x109][1]
    if not (2<width<=32768 and 2<height<=32768):raise ValueError('Invalid raw geometry')
    blob=tags[0x110][1]
    if not isinstance(blob,bytes) or len(blob)<12:raise ValueError('Missing per-body calibration blob')
    endian='<' if blob[:4]==b'IIII' else '>' if blob[:4]==b'MMMM' else None
    if endian is None:raise ValueError('Unknown calibration byte order')
    at=struct.unpack_from(endian+'I',blob,8)[0]
    if at+8>len(blob):raise ValueError('Calibration directory outside blob')
    n=struct.unpack_from(endian+'I',blob,at)[0]
    if n>65536 or at+8+n*12>len(blob):raise ValueError('Invalid calibration directory')
    defects=[];entries=[]
    for i in range(n):
        tag,size,value=struct.unpack_from(endian+'3I',blob,at+8+12*i)
        if size and value+size>len(blob):raise ValueError('Calibration payload outside blob')
        entries.append({'tag':hex(tag),'size':size})
        if tag==0x400:
            if size%8:raise ValueError('Invalid defect record size')
            for pos in range(value,value+size,8):
                rec=list(struct.unpack_from(endian+'4H',blob,pos))
                if rec[0]>=width or rec[1]>=height:raise ValueError('Defect coordinate outside sensor')
                defects.append(rec)
    profile={'serial':serial,'raw_width':width,'raw_height':height,'cfa':cfa,
             'calibration_sha256':hashlib.sha256(blob).hexdigest(),
             'source_iiq_sha256':hashlib.sha256(data).hexdigest(),
             'source':'original IIQ 0x110/0x400; independent same-CFA repair, other calibration tags retained but not applied',
             'calibration_entries':entries,'defects':defects,
             'unhandled_defect_types':sorted({r[2] for r in defects}-{129,131,137})}
    if model_id is not None:profile['model_id']=model_id
    return profile,blob

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('iiq',type=Path);p.add_argument('output_directory',type=Path)
    p.add_argument('--cfa',choices=['GBRG','RGGB','BGGR','GRBG'],required=True)
    p.add_argument('--model-id',type=lambda s:int(s,0))
    a=p.parse_args();profile,blob=extract(a.iiq,a.cfa,a.model_id)
    a.output_directory.mkdir(parents=True,exist_ok=True)
    stem=a.output_directory/profile['serial'];dest=stem.with_suffix('.json')
    if dest.exists():
        old=json.loads(dest.read_text())
        if any(old.get(key)!=profile.get(key) for key in ('calibration_sha256','raw_width','raw_height','cfa','model_id')):
            raise ValueError('Different calibration already cached for this SN; preserve it and inspect calibration IDs before replacing')
    stem.with_suffix('.bin').write_bytes(blob)
    dest.write_text(json.dumps(profile,separators=(',',':'))+'\n')
    print(json.dumps({'profile':str(dest),'serial':profile['serial'],'calibration_sha256':profile['calibration_sha256'],'records':len(profile['defects']),'unhandled_defect_types':profile['unhandled_defect_types']}))
if __name__=='__main__':main()
