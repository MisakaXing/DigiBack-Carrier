#!/usr/bin/env python3
"""Wait for X protocol readiness; this cannot verify physical panel illumination."""
import subprocess
import time

deadline = time.monotonic() + 15
while time.monotonic() < deadline:
    try:
        if subprocess.run(['/usr/bin/xdpyinfo'], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL, timeout=2).returncode == 0:
            raise SystemExit(0)
    except subprocess.TimeoutExpired:
        pass
    time.sleep(.1)
raise SystemExit('camera display did not become ready within 15 seconds')
