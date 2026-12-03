"""Read-only PPB evidence verification and small PGM preview; no dependencies."""
from array import array
import hashlib
import json
from pathlib import Path
import sys

d = Path(sys.argv[1])
r = json.loads((d/'result.json').read_text())
assert r['rx_mode'] == 'ppb' and r['iso_header_bytes'] == 8
assert r['cleanup_ok'] and r['frame']['transport_complete']
wire = (d/'iso-payload.bin').read_bytes()
sensor = (d/'sensor.u16be.raw').read_bytes()
dma = (d/'dma-stopped.bin').read_bytes()
assert not r['camera']['private_packet_header']
capacity = 2048
assert len(wire) % capacity == 0
assert dma[:len(wire)] == wire
tail_non_a5 = sum(b != 0xa5 for b in dma[len(wire):])
packets = [json.loads(x) for x in (d/'packets.jsonl').read_text().splitlines()]
assert len(packets) == len(wire)//capacity == r['frame']['image_packets']
pos = 0
for i, meta in enumerate(packets):
    p = wire[i*capacity:(i+1)*capacity]
    assert meta['slot'] == i and meta['payload_bytes'] == capacity
    n = min(capacity, len(sensor)-pos)
    assert sensor[pos:pos+n] == p[:n]
    pos += n
assert pos == len(sensor) == r['camera']['sensor_bytes']
assert hashlib.sha256(sensor).hexdigest() == r['frame']['sensor_sha256']
assert hashlib.sha256(wire).hexdigest() == r['frame']['wire_sha256']
pixels = array('H'); pixels.frombytes(sensor)
if sys.byteorder == 'little': pixels.byteswap()
hist = [0]*65536
for x in pixels: hist[x] += 1
def percentile(q):
    target = int((len(pixels)-1)*q); total = 0
    for i,n in enumerate(hist):
        total += n
        if total > target: return i
width, height = r['camera']['width'], r['camera']['height']
assert len(pixels) == width*height
# Sample 2x2 Bayer-cell means every six source pixels, retaining aspect ratio.
xs, ys = range(0,width-1,6), range(0,height-1,6)
values = []
for y in ys:
    for x in xs:
        i = y*width+x
        values.append((pixels[i]+pixels[i+1]+pixels[i+width]+pixels[i+width+1])/4)
ordered = sorted(values)
lo,hi = ordered[int(len(ordered)*.01)],ordered[int(len(ordered)*.995)]
image = bytes(round((max(0,min(1,(v-lo)/max(1,hi-lo)))**(1/2.2))*255) for v in values)
preview = d/'sensor-grayscale-overview.pgm'
preview.write_bytes(f'P5\n{len(xs)} {len(ys)}\n255\n'.encode()+image)
audit = {
    'independent_packet_dma_sensor_match': True,
    'sequence_contiguous': None, 'sequence_note':'Plain LP payload has no vendor sequence; host slot order checked', 'packet_count':len(packets),
    'unused_dma_sentinel_intact':tail_non_a5 == 0, 'dma_tail_non_a5_bytes':tail_non_a5, 'dma_tail_note':'Additional bytes beyond consumed image; retained for separate analysis',
    'nonzero_u16':len(pixels)-hist[0], 'total_u16':len(pixels),
    'u16_percentiles_0_1_50_99_100':[percentile(q) for q in [0,.01,.5,.99,1]],
    'mean_u16':sum(i*n for i,n in enumerate(hist))/len(pixels),
    'counter_before':r['counter_before'], 'counter_after':r['counter_after'],
    'preview':'Sampled 2x2 Bayer means, percentile stretch/gamma; no WB/calibration/defect correction',
    'hashes':{name:hashlib.sha256((d/name).read_bytes()).hexdigest() for name in ['iso-payload.bin','sensor.u16be.raw','dma-stopped.bin','sensor-grayscale-overview.pgm']}
}
(d/'independent-audit.json').write_text(json.dumps(audit,indent=2)+'\n')
print(json.dumps(audit,indent=2))
