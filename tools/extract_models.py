"""Read Capture One's model records without loading or executing its DLL.

VA/stride/sentinel are established by REA FUN_10237fc0, not name heuristics.
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

source = Path(sys.argv[1])
destination = Path(sys.argv[2])
data = source.read_bytes()
pe = struct.unpack_from('<I', data, 0x3c)[0]
count = struct.unpack_from('<H', data, pe + 6)[0]
optional = pe + 24
size = struct.unpack_from('<H', data, pe + 20)[0]
image_base = struct.unpack_from('<I', data, optional + 28)[0]
sections = [struct.unpack_from('<4I', data, optional + size + i * 40 + 8)
            for i in range(count)]

def offset(va):
    rva = va - image_base
    for virtual_size, section_rva, raw_size, raw_offset in sections:
        if section_rva <= rva < section_rva + raw_size:
            return raw_offset + rva - section_rva
    raise ValueError(f'VA outside file-backed sections: {va:#x}')

def ascii_string(va):
    at = offset(va)
    end = data.index(b'\0', at, at + 128)
    return data[at:end].decode('ascii')

models = []
for index in range(128):
    va = 0x103895c0 + index * 48
    at = offset(va)
    model, name_ptr, third = struct.unpack_from('<III', data, at)
    name = ascii_string(name_ptr)
    values = struct.unpack_from('<10H', data, at + 12)
    isos = list(values[:values.index(0)] if 0 in values else values)
    models.append(dict(model_id=model, name=name, iso=isos,
                       va=hex(va), record_hex=data[at:at+48].hex()))
    if model == 0xffffff:
        break
else:
    raise ValueError('Model table sentinel not found')

aliases = []
for index in range(64):
    va = 0x10389500 + index * 16
    model, parent, name_ptr, third = struct.unpack_from('<4I', data, offset(va))
    if model == 0xffffff:
        break
    aliases.append(dict(model_id=model, parent_id=parent,
                        name=ascii_string(name_ptr), va=hex(va)))
else:
    raise ValueError('Alias sentinel not found')

result = dict(source=str(source.resolve()),
              source_sha256=hashlib.sha256(data).hexdigest(),
              method='PE section-mapped static bytes; REA FUN_10237fc0 stride/sentinel',
              models=models, aliases=aliases,
              limitations=['Identification and factory ISO lists only; no hardware validation.',
                           'Capture One 9.0.1 scope; newer models are not covered.',
                           'Direct ISO capability uses a separate dynamic list.'])
destination.write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
for item in models + aliases:
    print(f"{item['model_id']:#08x} {item['name']}: {item.get('iso', 'alias')}")
