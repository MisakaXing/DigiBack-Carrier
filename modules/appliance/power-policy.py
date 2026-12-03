#!/usr/bin/env python3
"""Apply reversible CPU and GPU frequency ceilings for the appliance."""

import argparse
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re
import tempfile

CPU_ROOT = Path("/sys/devices/system/cpu/cpufreq")
DEVFREQ_ROOT = Path("/sys/class/devfreq")
STATE = Path("/run/phaseone-frequency-ceilings.json")
CPU_CEILING_KHZ = 1_104_000
GPU_CEILING_HZ = 400_000_000


def devices(cpu_root, devfreq_root):
    for path in sorted(cpu_root.glob("policy*")):
        if re.fullmatch(r"policy\d+", path.name) and (path / "scaling_max_freq").is_file():
            yield f"cpu:{path.name}", path, "scaling_", CPU_CEILING_KHZ
    for path in sorted(devfreq_root.glob("*.gpu")):
        if (path / "max_freq").is_file():
            yield f"gpu:{path.name}", path, "", GPU_CEILING_HZ


def read_limit(path):
    value = int(path.read_text())
    if value <= 0:
        raise RuntimeError("调频上限读数无效")
    return value


def set_limit(path, value):
    path.write_text(f"{value}\n")
    if read_limit(path) > value:
        raise RuntimeError("调频上限读回失败")


def save_limits(state, values):
    with tempfile.NamedTemporaryFile(mode="w", dir=state.parent, delete=False) as file:
        temporary = Path(file.name)
        try:
            json.dump(values, file)
            file.flush()
            os.fsync(file.fileno())
            os.replace(temporary, state)
        finally:
            temporary.unlink(missing_ok=True)


def configure(enabled, cpu_root=CPU_ROOT, devfreq_root=DEVFREQ_ROOT, state=STATE):
    with state.with_suffix(".lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        limits = {}
        caps = {}
        for name, path, prefix, ceiling in devices(cpu_root, devfreq_root):
            limits[name] = path / f"{prefix}max_freq"
            if enabled:
                supported = (path / f"{prefix}available_frequencies").read_text().split()
                minimum = read_limit(path / f"{prefix}min_freq")
                choices = [int(freq) for freq in supported if minimum <= int(freq) <= ceiling]
                if choices:
                    caps[name] = max(choices)

        try:
            saved = json.loads(state.read_text())
        except FileNotFoundError:
            saved = {}
        if not isinstance(saved, dict) or any(type(value) is not int or value <= 0 for value in saved.values()):
            raise RuntimeError("无法恢复先前的调频设置")

        before = {name: read_limit(path) for name, path in limits.items()}
        if enabled:
            # Write the original bounds before touching sysfs. Reapplying during
            # an application restart must keep those original values.
            target = {name: min(before[name], ceiling) for name, ceiling in caps.items()}
            original = dict(saved)
            for name, limit in target.items():
                if limit < before[name]:
                    original.setdefault(name, before[name])
            if original != saved:
                save_limits(state, original)
        else:
            target = {name: value for name, value in saved.items() if name in limits}

        attempted = []
        try:
            for name, value in target.items():
                if value != before[name]:
                    attempted.append(name)
                    set_limit(limits[name], value)
        except (OSError, ValueError, RuntimeError):
            for name in reversed(attempted):
                with contextlib.suppress(OSError, ValueError, RuntimeError):
                    set_limit(limits[name], before[name])
            raise

        if not enabled:
            state.unlink(missing_ok=True)
        return {name: read_limit(path) for name, path in limits.items()}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=("normal", "saving"))
    try:
        print(json.dumps({"frequency_limits": configure(parser.parse_args().profile == "saving")}))
    except (OSError, ValueError, RuntimeError) as error:
        print(json.dumps({"error": str(error)}, ensure_ascii=False))
        raise SystemExit(1)
