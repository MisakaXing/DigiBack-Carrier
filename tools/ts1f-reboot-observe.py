#!/usr/bin/env python3
"""Explicit normal reboot with bounded serial capture; never retries reboot."""
import argparse
from pathlib import Path
import re
import serial
import time

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--output',required=True,type=Path)
p.add_argument('--seconds',type=int,default=90)
a=p.parse_args()
if not 20<=a.seconds<=180:p.error('seconds must be 20..180')
if a.output.exists():raise SystemExit('Refusing to overwrite an earlier boot capture')
s=serial.Serial(port=None,baudrate=1500000,timeout=.2,write_timeout=3,exclusive=True)
s.dtr=False;s.rts=False;s.port='/dev/cu.usbmodem5AE71247801'
data=bytearray();pending=b'';root=False
try:
    s.open();s.reset_input_buffer();s.write(b'systemctl reboot\r');s.flush()
    end=time.monotonic()+a.seconds
    while time.monotonic()<end:
        block=s.read(32768)
        if not block:continue
        data.extend(block);pending+=block
        while b'\n' in pending:
            line,pending=pending.split(b'\n',1)
            text=line.decode('utf-8','backslashreplace')
            if re.search(r'firewire|scbf|guid|panic|failed|single-fill|root@|Starting kernel|Linux version',text,re.I):
                print(text,flush=True)
        start=data.find(b'Linux version')
        if start>=0 and b'root@taishanpi:' in data[start:]:
            root=True;break
finally:
    if s.is_open:s.close()
    a.output.parent.mkdir(parents=True,exist_ok=True);a.output.write_bytes(data)
print('BOOT_CAPTURE_BYTES',len(data),'NEW_KERNEL',b'Linux version' in data,'ROOT_PROMPT',root,flush=True)
if not root:raise SystemExit(1)
