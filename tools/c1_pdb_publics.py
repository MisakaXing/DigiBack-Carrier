"""Read MSF7 public symbols and map PE segment offsets, without loading the DLL.

This is a bounded S_PUB32 inventory, not a PDB type/local-variable decoder.
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

dll, pdb, dest = map(Path, sys.argv[1:4])
b = dll.read_bytes()
p = pdb.read_bytes()
assert p.startswith(b'Microsoft C/C++ MSF 7.00')
block, _, _, directory_size, _, block_map = struct.unpack_from('<6I', p, 32)
u32 = lambda data, at: struct.unpack_from('<I', data, at)[0]
directory_blocks = struct.unpack_from('<' + 'I' * ((directory_size + block - 1)//block), p, block_map*block)
directory = b''.join(p[i*block:(i+1)*block] for i in directory_blocks)[:directory_size]
n = u32(directory, 0)
sizes = struct.unpack_from('<' + 'I'*n, directory, 4)
at, streams = 4+4*n, []
for size in sizes:
    count = 0 if size == 0xffffffff else (size+block-1)//block
    blocks = struct.unpack_from('<' + 'I'*count, directory, at)
    at += 4*count
    streams.append(b''.join(p[i*block:(i+1)*block] for i in blocks)[:size] if count else b'')
dbi = streams[3]
symbols_index = struct.unpack_from('<H', dbi, 20)[0]
pe = u32(b, 0x3c)
optional = pe+24
base = struct.unpack_from('<Q', b, optional+24)[0]
sections = []
for i in range(struct.unpack_from('<H', b, pe+6)[0]):
    off = optional + struct.unpack_from('<H', b, pe+20)[0] + i*40
    sections.append(dict(name=b[off:off+8].rstrip(b'\0').decode(), rva=u32(b, off+12)))
rsds_at = b.index(b'RSDS')
assert b[rsds_at+4:rsds_at+20] == streams[1][12:28], 'PDB GUID mismatch'
assert u32(b,rsds_at+20) == u32(streams[1],8), 'PDB age mismatch'
symbols, at = [], 0
records = streams[symbols_index]
while at + 4 <= len(records):
    length, kind = struct.unpack_from('<HH', records, at)
    if length < 2: break
    if kind == 0x110e:
        flags, offset, segment = struct.unpack_from('<IIH', records, at+4)
        name = records[at+14:at+2+length].split(b'\0')[0].decode('utf-8',errors='replace')
        if 0 < segment <= len(sections):
            symbols.append(dict(name=name, va=hex(base+sections[segment-1]['rva']+offset), segment=segment, offset=offset, flags=flags))
    at += 2+length
result = dict(dll=str(dll.resolve()), dll_sha256=hashlib.sha256(b).hexdigest(), pdb=str(pdb.resolve()), pdb_sha256=hashlib.sha256(p).hexdigest(), guid_age_match=True, image_base=hex(base), symbols=symbols, limitations=['S_PUB32 only; original names, not proof of execution or call order.'])
dest.write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
print(json.dumps({k:v for k,v in result.items() if k!='symbols'},indent=2))
print('public symbols:',len(symbols))
