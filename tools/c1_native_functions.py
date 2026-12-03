"""Static PE disassembly selected by GUID/age-checked PDB public symbols.

Adds exact-address call names and file-backed printable RIP-relative strings.
Does not claim that every instruction/function is executed or that the next
public symbol always marks a function end. Original objdump text is retained.
"""
import bisect
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

inventory, pattern, out = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
d = json.loads(inventory.read_text())
b = Path(d['dll']).read_bytes()
assert d['guid_age_match']
base = int(d['image_base'], 16)
pe = struct.unpack_from('<I', b, 60)[0]
sect = pe+24+struct.unpack_from('<H', b, pe+20)[0]
sections = [struct.unpack_from('<4I', b, sect+i*40+8)
            for i in range(struct.unpack_from('<H', b, pe+6)[0])]
def memory(va):
    for _, rva, size, off in sections:
        if rva <= va-base < rva+size:
            start = off+va-base-rva
            return b[start:min(start+512, off+size)]
    return b''
symbols = {}
for s in d['symbols']:
    symbols.setdefault(int(s['va'], 16), []).append(s['name'])
addresses = sorted(symbols)
out.mkdir(parents=True, exist_ok=True)
index = []
for start in addresses:
    if not any(re.search(pattern,n) for n in symbols[start]): continue
    end = addresses[bisect.bisect_right(addresses, start)]
    raw = subprocess.check_output(['/usr/bin/objdump', '-d',
          '--start-address='+hex(start), '--stop-address='+hex(end), d['dll']], text=True)
    path = out/(hex(start)+'.asm')
    path.write_text(raw)
    lines = []
    for line in raw.splitlines():
        call = re.search(r'(?:callq|jmp)\s+(0x[0-9a-f]+)', line)
        if call and int(call[1],16) in symbols:
            line += ' ; SYMBOL='+' | '.join(symbols[int(call[1],16)])
        ref = re.search(r'# (0x[0-9a-f]+)$', line)
        if ref:
            text = memory(int(ref[1],16)).split(b'\0')[0]
            if 3 <= len(text) < 200 and all(32 <= c < 127 for c in text):
                line += ' ; STRING='+text.decode('ascii')
        lines.append(line)
    path.with_suffix('.named.asm').write_text('\n'.join(lines)+'\n')
    index.append(dict(start=hex(start), next_public_symbol=hex(end), names=symbols[start], raw=str(path)))
    print(hex(start), symbols[start][0])
(out/'index.json').write_text(json.dumps(index,ensure_ascii=False,indent=2)+'\n')
