"""Independent offline/reference payload and stopped-DMA audit for host ISO tests."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

p = argparse.ArgumentParser()
p.add_argument('directory', type=Path)
a = p.parse_args()
d = a.directory
r = json.loads((d/'result.json').read_text())
ready = json.loads((d/'ready.json').read_text())
size, count, seed = ready['size'], ready['count'], ready['seed']
data = (d/'rx-payload.bin').read_bytes()
dma = (d/'dma-stopped.bin').read_bytes()
assert len(data) % size == 0

def expected(index):
    prefix = struct.pack('>III', 0x40000000 | (index+1), seed, (~(index+1)) & 0xffffffff)
    if index % 4 < 3:
        return prefix + struct.pack('>I', [0x11111111, 0x55555555, 0xaaaaaaaa][index % 4]) * (size//4-3)
    words = []
    for j in range(3, size//4):
        value = (seed + index*0x9e3779b9 + j*0x01030507) & 0xffffffff
        shift = j % 31
        words.append(((value << shift) | (value >> (32-shift))) & 0xffffffff)
    return prefix + struct.pack('>'+'I'*len(words), *words)

seqs, corrupt = [], []
for offset in range(0, len(data), size):
    packet = data[offset:offset+size]
    tagseq = struct.unpack_from('>I', packet)[0]
    seq = tagseq & 0xffffff
    seqs.append(seq)
    if tagseq >> 24 != 0x40 or not 1 <= seq <= count or packet != expected(seq-1):
        corrupt.append({'record':offset//size, 'sequence':seq})
statuses = {}
pos = 0
for i in range(len(seqs)):
    packet = data[i*size:(i+1)*size]
    if ready['mode'] == 'ppb':
        assert dma[pos:pos+size] == packet
        pos += size
    else:
        header = struct.unpack_from('<I', dma, pos)[0]
        assert header >> 16 == size and (header >> 8) & 63 == 0 and (header >> 4) & 15 == 10
        assert dma[pos+4:pos+4+size] == packet
        trailer = struct.unpack_from('<I', dma, pos+4+size)[0]
        status = trailer >> 16
        assert status & 31 == 0x11 and status & (1 << 11) == 0 and (status >> 5) & 7 == 2
        statuses[hex(status)] = statuses.get(hex(status), 0)+1
        pos += size+8
assert all(v == 0xa5 for v in dma[pos:])
missing = sorted(set(range(1,count+1))-set(seqs))
report = {'mode':ready['mode'], 'packets':len(seqs), 'missing_sequences':missing,
          'duplicate_count':len(seqs)-len(set(seqs)), 'strictly_increasing':all(b>a for a,b in zip(seqs,seqs[1:])),
          'payload_corruption_count_by_own_sequence':len(corrupt), 'corrupt_examples':corrupt[:10],
          'dma_matches_received_bytes':True, 'dma_unused_tail_a5':True, 'status16_histogram':statuses,
          'payload_sha256':hashlib.sha256(data).hexdigest(), 'dma_sha256':hashlib.sha256(dma).hexdigest(),
          'exact_complete_stream':not missing and not corrupt and seqs==list(range(1,count+1)),
          'note':'A missing packet shifts expected arrival index; this independent audit compares each packet to its own explicit sequence.'}
assert report['payload_sha256'] == r['payload_sha256']
(d/'independent-audit.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report,indent=2))
