#!/usr/bin/env python3
"""Copy a network-synchronized Linux clock into the carrier's RK809 RTC."""
import re
import subprocess
import time
from pathlib import Path


STATUS_QUERY = "rv 0 leap,stratum,peer,reftime,clock,offset"
MAX_REFERENCE_AGE = 1800  # Covers the default ntpd maximum poll interval.


TIME_OFF = Path("/etc/phaseone/network-time.disabled")


def command(*args):
    return subprocess.run(args, check=True, text=True, capture_output=True, timeout=5).stdout


def station_connected():
    connections = command("nmcli", "-t", "-f", "UUID,TYPE", "connection", "show", "--active")
    for line in connections.splitlines():
        uuid, _, kind = line.partition(":")
        if kind in ("802-3-ethernet", "ethernet"):
            # A local/shared Ethernet link alone is not evidence of upstream time.
            for version in ("ipv4", "ipv6"):
                method = command("nmcli", "-g", version + ".method", "connection", "show", "uuid", uuid).strip()
                if method in ("auto", "manual", "dhcp"):
                    return True
            continue
        if kind not in ("802-11-wireless", "wifi"):
            continue
        mode = command("nmcli", "-g", "802-11-wireless.mode", "connection", "show", "uuid", uuid).strip()
        if mode in ("infrastructure", "", "--"):
            return True
    return False


def ntp_synchronized(status):
    fields = dict(re.findall(r"(?:^|[,\n])\s*(\w+)=([^,\n]+)", status))
    if fields.get("leap", "").strip() not in ("00", "01", "10"):
        return False
    try:
        if not (0 < int(fields["stratum"]) < 16 and int(fields["peer"]) > 0):
            return False
        if not abs(float(fields["offset"])) < 1000:
            return False
        ref, now = (int(fields[key].split()[0].replace(".", ""), 16) for key in ("reftime", "clock"))
    except (IndexError, KeyError, ValueError):
        return False
    # NTP timestamps are 32.32 fixed-point with a 32-bit seconds field.
    return ref != 0 and (now - ref) % (1 << 64) <= MAX_REFERENCE_AGE << 32


def rk809_rtc():
    for rtc in sorted(Path("/sys/class/rtc").glob("rtc*")):
        if (rtc / "name").read_text().startswith("rk808-rtc") and "0-0020" in (rtc / "device").resolve().parts:
            return Path("/dev") / rtc.name
    raise RuntimeError("RK809 RTC device is missing")


def synchronize(wait_seconds=180):
    deadline = time.monotonic() + wait_seconds
    while True:
        try:
            if TIME_OFF.exists() or not station_connected():
                return False
            synced = ntp_synchronized(command("ntpq", "-n", "-c", STATUS_QUERY))
        except (OSError, subprocess.SubprocessError):
            synced = False
        if synced:
            rtc = rk809_rtc()
            if TIME_OFF.exists():
                return False
            command("hwclock", "--systohc", "--utc", "--rtc", str(rtc))
            print(f"NTP synchronized Linux time saved to {rtc}", flush=True)
            return True
        if time.monotonic() >= deadline:
            print("NTP has no recent synchronized time; RTC write skipped", flush=True)
            return False
        time.sleep(3)


if __name__ == "__main__":
    synchronize()
