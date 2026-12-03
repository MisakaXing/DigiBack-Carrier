#!/usr/bin/env python3
"""Read-only verification of the completed TS1F gain-preparation capture trial."""
from pathlib import Path
import hashlib
import json
import sys

base=Path(sys.argv[1])
expected_frames=int(sys.argv[2])
rows=[]
for sequence in range(1,expected_frames+1):
    folder=base/f'frame-{sequence:06d}'
    capture=json.loads((folder/'capture.json').read_text())
    meta=json.loads((folder/'meta.json').read_text())
    render=json.loads((folder/'developed.jpg.json').read_text())
    restore=[json.loads(l) for l in (folder/'restore.jsonl').read_text().splitlines()]
    assert capture['complete'] and capture['cleanup_ok']
    assert (folder/'iso-full.bin').stat().st_size==12855296
    assert (folder/'sensor-u16le.bin').stat().st_size==12854400
    digest=hashlib.sha256((folder/'sensor-u16le.bin').read_bytes()).hexdigest()
    assert digest==render['raw_sha256']
    packet_count=offset=0
    for line in (folder/'packets.jsonl').open():
        packet=json.loads(line); m=packet['meta']
        assert packet['wire_offset']==offset and m['slot']==packet_count
        assert m['generation']==meta['camera_status']['generation']
        assert ((m['timestamp']>>16)&31)==17, 'non-complete received packet status'
        offset+=m['length'];packet_count+=1
    assert packet_count==6277 and offset==12855296
    assert capture['counter_after']==((capture['counter_before']+1)&0xffffffff)
    disable=[r for r in restore if r['event']=='restore_disable_transfer']
    assert len(disable)==1 and disable[0]['ok'] and disable[0]['settle_ms']>=100
    assert render['gpu'] and render['renderer']=='Mali-G52'
    assert render['dimensions']==[3072,2047]
    assert render['factory_defects']['calibration_sha256']=='e2562ac312d0fde38d39707ee71ab6851786ac49416dba26b943db3b8a4969f0'
    jpeg=folder/'developed.jpg'
    with jpeg.open('rb') as f:
        assert f.read(2)==b'\xff\xd8';f.seek(-2,2);assert f.read()==b'\xff\xd9'
    rows.append({'frame':sequence,'counter_before':capture['counter_before'],
                 'counter_after':capture['counter_after'],'generation':meta['camera_status']['generation'],
                 'raw_sha256':digest,'raw_bytes':12854400,'wire_bytes':offset,
                 'packets':packet_count,'jpeg_bytes':jpeg.stat().st_size,'jpeg_dimensions':render['dimensions'],
                 'disable_settle_ms':disable[0]['settle_ms']})
assert len({r['raw_sha256'] for r in rows})==expected_frames
assert len({r['generation'] for r in rows})==1
for previous,current in zip(rows,rows[1:]):
    assert previous['counter_after']==current['counter_before']
session=[json.loads(l) for l in (base/'session-restore.jsonl').read_text().splitlines()]
gain=[r for r in session if r['event']=='frame_gain_prepared']
assert len(gain)>=expected_frames-1
assert all(r['same_value_write'] and not r['transfer_enabled'] and r['value']==0 for r in gain)
waits=[r for r in session if r['event']=='rearm_delay_finished']
assert len(waits)>=expected_frames and all(r['elapsed_ms']>=5000 and not r['generation_changed'] and not r['cancelled'] for r in waits)
print(json.dumps({'passed':True,'capture_directory':str(base),'frames':rows,
                  'gain_refreshes_observed':len(gain),'minimum_arm_delay_ms':min(r['elapsed_ms'] for r in waits),
                  'scope':'transport, files, counters, GPU output, gain writes, cleanup; long-term stability unproven'},indent=2))
