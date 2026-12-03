#!/usr/bin/env python3
"""Download an existing board evidence file over the serial console (read only)."""
import argparse
import base64
import hashlib
from pathlib import Path
import re
import shlex
import time
import uuid

import serial

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('remote')
p.add_argument('local', type=Path)
p.add_argument('--sha256', help='Expected archive digest; checked before writing')
a = p.parse_args()
if a.local.exists():
    raise SystemExit('Destination already exists')
tag = uuid.uuid4().hex.encode()
begin = b'P1_BEGIN_' + tag
end = b'P1_END_' + tag
# Asynchronous kernel console messages can otherwise appear inside base64.
# Suppress console printing only for the child shell's lifetime. The printk
# ring remains active, and EXIT restores all four original console settings.
remote = "\n".join([
    'p1_printk_before=$(cat /proc/sys/kernel/printk)',
    "trap 'printf \"%s\\n\" \"$p1_printk_before\" > /proc/sys/kernel/printk' EXIT",
    'dmesg -n 1',
    "printf '\\n%s\\n'" % begin.decode(),
    'base64 ' + shlex.quote(a.remote),
    "printf '\\n%s\\n'" % end.decode(),
])
command = 'sh -c ' + shlex.quote(remote) + '\r'
port = serial.Serial(port=None, baudrate=1500000, timeout=.15,
                     write_timeout=4, exclusive=True)
port.port = '/dev/cu.usbmodem5AE71247801'
port.dtr = False
port.rts = False
with port:
    port.write(b'\r')
    time.sleep(.3)
    port.reset_input_buffer()
    data = command.encode()
    for i in range(0, len(data), 32):
        port.write(data[i:i + 32])
        port.flush()
        time.sleep(.02)
    result = bytearray()
    deadline = time.monotonic() + 50
    while time.monotonic() < deadline:
        result.extend(port.read(32768))
        if b'\n' + end + b'\r\n' in result:
            break
match = re.search(rb'\r?\n' + begin + rb'\r?\n(.*?)\r?\n' + end + rb'\r?\n',
                  result, re.S)
if not match:
    raise SystemExit('Transfer incomplete; destination not written')
raw = base64.b64decode(re.sub(rb'\s+', b'', match[1]), validate=True)
digest = hashlib.sha256(raw).hexdigest()
if a.sha256 and digest != a.sha256:
    raise SystemExit('Digest mismatch; destination not written')
with a.local.open('xb') as out:
    out.write(raw)
print('RECEIVED', len(raw), 'SHA256', digest, 'TO', a.local)
