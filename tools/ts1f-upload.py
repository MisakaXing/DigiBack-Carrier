#!/usr/bin/env python3
"""Transfer a file to the TS1F serial console with an end-to-end SHA-256 check."""
import argparse
import gzip
import hashlib
import pathlib
import serial
import shlex
import time
import uuid

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--port', default='/dev/cu.usbmodem5AE71247801')
p.add_argument('--baud', type=int, default=1500000)
p.add_argument('source', type=pathlib.Path)
p.add_argument('destination')
a = p.parse_args()
data = a.source.read_bytes()
digest = hashlib.sha256(data).hexdigest()
# The console also intercepts the printable lowercase sequence "fiq": all five
# occurrences in a base64 upload matched the five debugger entries exactly.
# Hex uses no i/q and no control bytes. Verify the original bytes at the end.
wire = gzip.compress(data, mtime=0).hex().encode('ascii')
# Pacing alone can exceed two minutes for a release CLI. Bound the receiver
# from the actual wire length, leaving time for console/USB scheduling.
receive_timeout = max(120, int(len(wire) / 128 * .012) + 90)
tag = uuid.uuid4().hex
code = f"""
import gzip,hashlib,os,select,sys,termios,time,tty
path={a.destination!r}
expected={digest!r}
remaining={len(wire)}
before=termios.tcgetattr(0)
temporary=path+'.upload-{tag}'
try:
 tty.setraw(0)
 os.makedirs(os.path.dirname(path),exist_ok=True)
 os.write(1,b'P1_READY_{tag}\\n')
 encoded=bytearray()
 deadline=time.monotonic()+{receive_timeout}
 while remaining:
  if time.monotonic()>=deadline or not select.select([0],[],[],15)[0]:
   raise TimeoutError('serial upload data timeout')
  block=os.read(0,min(remaining,16384))
  if not block: raise RuntimeError('short serial upload')
  encoded.extend(block)
  remaining-=len(block)
 payload=gzip.decompress(bytes.fromhex(encoded.decode('ascii')))
 if len(payload)!={len(data)} or hashlib.sha256(payload).hexdigest()!=expected:
  raise RuntimeError('decoded upload length or SHA-256 mismatch')
 with open(temporary,'xb') as target:
  target.write(payload)
  target.flush()
  os.fsync(target.fileno())
 with open(temporary,'rb') as source: actual=hashlib.file_digest(source,'sha256').hexdigest()
 if actual!=expected: raise RuntimeError('SHA-256 mismatch')
 os.chmod(temporary,{a.source.stat().st_mode & 0o777})
 os.replace(temporary,path)
 os.write(1,b'P1_OK_{tag}\\n')
finally:
 termios.tcsetattr(0,termios.TCSANOW,before)
"""
terminal = serial.Serial(port=None, baudrate=a.baud, timeout=.2,
                         write_timeout=20, exclusive=True)
terminal.dtr = False
terminal.rts = False
terminal.port = a.port
with terminal:
    terminal.reset_input_buffer()
    command = ('python3 -c ' + shlex.quote(code) + '\r').encode()
    for offset in range(0, len(command), 64):
        terminal.write(command[offset:offset + 64])
        terminal.flush()
        time.sleep(.01)
    received = b''
    deadline = time.monotonic()+10
    while b'P1_READY_'+tag.encode()+b'\n' not in received:
        received += terminal.read(16384)
        if time.monotonic()>deadline:
            raise SystemExit('Receiver did not enter transfer mode\n'+received.decode(errors='replace'))
    # The FIQ console RX path is substantially slower than the UART line rate.
    # Bound bursts as well as removing control bytes; do not overflow its FIFO.
    for offset in range(0,len(wire),128):
        terminal.write(wire[offset:offset+128])
        terminal.flush()
        time.sleep(.012)
        if offset and offset % 131072 == 0:
            print(f'ASCII upload progress {offset}/{len(wire)}', flush=True)
    terminal.flush()
    received = b''
    deadline = time.monotonic()+30
    while b'P1_OK_'+tag.encode()+b'\n' not in received:
        received += terminal.read(16384)
        if time.monotonic()>deadline:
            raise SystemExit('Upload not confirmed\n'+received[-2000:].decode(errors='replace'))
print(f'{a.destination} {len(data)} bytes SHA256 {digest}; ASCII gzip wire {len(wire)} bytes')
