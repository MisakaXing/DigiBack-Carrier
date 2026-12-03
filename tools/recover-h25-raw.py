#!/usr/bin/env python3
"""Recover a saved H25 wire stream, requiring the original sensor hash to match."""
import argparse,hashlib,json,os,shutil,zipfile
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('source',type=Path);p.add_argument('output',type=Path);a=p.parse_args()
meta=json.loads((a.source/'meta.json').read_text())
assert meta['model_id']==80 and meta['packet_header_bytes']==4
wire=(a.source/'iso-full.bin').read_bytes()
assert hashlib.sha256(wire).hexdigest()==meta['wire_sha256'],'Wire checksum mismatch'
stream=bytearray();sequence=0;offset=0;generation=meta['generation'];slots=0
for line in (a.source/'packets.jsonl').read_text().splitlines():
    record=json.loads(line);packet=record['meta'];n=packet['length']
    assert record['wire_offset']==offset and packet['slot']==slots and packet['generation']==generation
    payload=wire[offset:offset+n];assert len(payload)==n
    offset+=n;slots+=1
    if not n:continue
    assert n>=4 and n%2==0
    if payload[0]!=0x40:continue
    sequence+=1;assert int.from_bytes(payload[1:4],'big')==sequence,'Image sequence mismatch'
    stream.extend(payload[4:])
assert offset==len(wire) and slots==meta['packets'] and sequence==meta['image_packets']
size=meta['raw_width']*meta['raw_height']*2
assert len(stream)>=size and len(stream)==meta['sensor_stream_bytes']
stream=stream[:size];sensor=bytearray(size)
sensor[0::2]=stream[1::2];sensor[1::2]=stream[0::2]
digest=hashlib.sha256(sensor).hexdigest()
assert digest==meta['sensor_sha256'],'Recovered RAW differs from original capture checksum'
a.output.mkdir(parents=True,exist_ok=False)
with (a.output/'sensor-u16le.bin').open('xb')as f:f.write(sensor);f.flush();os.fsync(f.fileno())
shutil.copy2(a.source/'meta.json',a.output/'meta.json')
record={'source':str(a.source),'recovered_from':'original iso-full.bin + packets.jsonl','sensor_sha256':digest,'matched_original_capture_hash':True,'image_packets':sequence,'bytes':size,'raw_dimensions':[meta['raw_width'],meta['raw_height']]}
(a.output/'recovery.json').write_text(json.dumps(record,indent=2)+'\n')
(a.output/'README.txt').write_text('H25 CC001193，第2张，ISO50。\n原始像素：4134×5488，16位无符号小端，GBRG Bayer；无文件头。\n未扣黑电平、未白平衡、未去马赛克、未套用ICC或曲线。\n由保存的火线包去除4字节包头并转换字节序恢复；SHA256与拍摄时记录完全一致。\n尺寸、裁切、旋转等信息见meta.json；色彩矩阵和日光增益是参考元数据，并非这只后背原厂完整标定。\n')
archive=a.output.with_suffix('.zip')
with zipfile.ZipFile(archive,'x',zipfile.ZIP_DEFLATED,compresslevel=3)as z:
    for file in a.output.iterdir():z.write(file,a.output.name+'/'+file.name)
os.sync();print(json.dumps(dict(record,archive=str(archive))),flush=True)
