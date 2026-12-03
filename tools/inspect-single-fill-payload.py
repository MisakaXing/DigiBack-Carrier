#!/usr/bin/env python3
"""Read-only inspection of private payload-only diagnostic output.

H25 fixed-size slots are a checked candidate interpretation; this does not
recover unavailable FireWire headers or certify an exposure/valid photograph.
"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path

def inspect(path, model):
    path=Path(path)
    digest=hashlib.sha256()
    total=nonzero=a5=0
    with path.open('rb') as f:
        while block:=f.read(1024*1024):
            digest.update(block);total+=len(block)
            nonzero+=len(block)-block.count(0);a5+=block.count(0xa5)
    raw_bytes=4134*5488*2 if model=='h25' else 3120*2060*2
    result={'source':str(path),'interpretation':model,'bytes':total,'sha256':digest.hexdigest(),
            'nonzero_stream_bytes':nonzero,'a5_stream_bytes':a5,'expected_sensor_bytes':raw_bytes,
            'hardware_iso_headers_available':False,'valid_photo':False,
            'scope':'Payload-only diagnostic; no physical packet headers, exposure validity or generation certification'}
    pixel_seen=pixel_nonzero=0
    errors=[];types=Counter();headers=0
    with path.open('rb') as f:
        if model=='h25':
            remaining=raw_bytes
            for seq in range(1,(raw_bytes+4091)//4092+1):
                f.seek((seq-1)*4096)
                h=f.read(4)
                if len(h)!=4:
                    errors.append({'sequence':seq,'error':'missing_private_header'});break
                headers+=1;types[h[0]]+=1
                if h[0]!=0x40 or int.from_bytes(h[1:],'big')!=seq:
                    if len(errors)<16:errors.append({'sequence':seq,'error':'header_mismatch','header':h.hex()})
                wanted=min(4092,remaining)
                b=f.read(wanted)
                pixel_seen+=len(b);pixel_nonzero+=len(b)-b.count(0);remaining-=len(b)
                if len(b)<wanted:
                    errors.append({'sequence':seq,'error':'short_sensor_data'});break
        else:
            remaining=raw_bytes
            while remaining and (b:=f.read(min(1024*1024,remaining))):
                pixel_seen+=len(b);pixel_nonzero+=len(b)-b.count(0);remaining-=len(b)
    result.update(sensor_candidate_bytes=pixel_seen,sensor_candidate_nonzero_bytes=pixel_nonzero,
                  expected_sensor_length_present=pixel_seen==raw_bytes)
    if model=='h25':
        result.update(private_headers_checked=headers,private_type_counts=dict(types),
                      fixed_slot_interpretation_errors=errors,
                      fixed_slot_private_sequence_consistent=not errors and pixel_seen==raw_bytes)
    return result

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('raw',type=Path);p.add_argument('--model',required=True,choices=['lightphase','h25'])
    p.add_argument('--summary',type=Path)
    a=p.parse_args();r=inspect(a.raw,a.model)
    text=json.dumps(r,ensure_ascii=False,indent=2)+'\n'
    if a.summary:
        with a.summary.open('x') as f:f.write(text)
    print(text,end='')
