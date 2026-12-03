#!/usr/bin/env python3
"""Run a bounded command on the connected TS1F root serial console."""
import argparse
import pathlib
import re
import serial
import time
import uuid

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--port', default='/dev/cu.usbmodem5AE71247801')
p.add_argument('--baud', type=int, default=1500000)
p.add_argument('--timeout', type=float, default=15)
p.add_argument('--output', type=pathlib.Path)
p.add_argument('command')
a = p.parse_args()
marker = 'P1_DONE_' + uuid.uuid4().hex
completion = re.compile(re.escape(marker.encode()) + rb'=([0-9]{1,3})\r?\n')
terminal = serial.Serial(port=None, baudrate=a.baud, timeout=.2,
                         write_timeout=4, exclusive=True)
# Set control-line states before opening the USB adapter. Console access must
# not depend on pyserial's default DTR/RTS assertion during each reconnect.
terminal.dtr = False
terminal.rts = False
terminal.port = a.port
with terminal:
    terminal.reset_input_buffer()
    command = ("export SYSTEMD_PAGER=cat PAGER=cat SYSTEMD_COLORS=0; " + a.command + "; printf '\\n" + marker + "=%s\\n' $?\r").encode()
    # Pace long console lines so the FIQ UART/shell input queue can drain.
    for offset in range(0, len(command), 64):
        terminal.write(command[offset:offset + 64])
        terminal.flush()
        time.sleep(.01)
    result = bytearray()
    deadline = time.monotonic() + a.timeout
    while time.monotonic() < deadline:
        result.extend(terminal.read(16384))
        # The echoed command contains %s, never a numeric completion status.
        if completion.search(result):
            break
    if a.output:
        a.output.parent.mkdir(parents=True, exist_ok=True)
        a.output.write_bytes(result)
    print(result.decode(errors='replace'))
    match = completion.search(result)
    if not match:
        raise SystemExit('Timed out before command completion')
    raise SystemExit(int(match.group(1)))
