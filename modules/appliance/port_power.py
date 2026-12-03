"""Read and switch R414's board-powered FireWire output enable."""
import fcntl
import json
from pathlib import Path
import sys


def control(action):
    if action not in ("status", "initialize", "on", "off"):
        raise ValueError("未知电源操作")
    compatible = Path("/proc/device-tree/compatible").read_bytes().split(b"\0")
    if b"rockchip,rk3566" not in compatible or not any(b"tspi" in x for x in compatible):
        raise RuntimeError("当前板型不支持此电源开关")
    pci = Path("/sys/bus/pci/devices/0000:01:00.0")
    if (pci/"vendor").read_text().strip() != "0x1106" or (pci/"device").read_text().strip() != "0x3403":
        raise RuntimeError("未找到 R414 火线控制器")
    root = Path("/sys/class/gpio")
    chip, = [p for p in root.glob("gpiochip*") if (p / "label").read_text().strip() == "gpio3"]
    if int((chip / "ngpio").read_text()) <= 23:
        raise RuntimeError("GPIO3_C7 超出有效范围")
    number = int((chip/"base").read_text()) + 23
    line = root / f"gpio{number}"
    with open("/run/phaseone-firewire-power-cycle.lock", "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if not line.exists():
            if action == "status":
                return {"configured": False}
            (root/"export").write_text(str(number))
        if action == "initialize":
            # Use the same first-start default as the original boot helper.
            # Keep both on and off settings when the application is restarted.
            action = "status" if (line / "direction").read_text().strip() == "out" else "on"
        if (line/"active_low").read_text().strip() != "0":
            raise RuntimeError("C7 极性不匹配")
        if action != "status":
            (line/"direction").write_text("high" if action == "on" else "low")
        if (line/"direction").read_text().strip() != "out":
            return {"configured": False}
        enabled = (line/"value").read_text().strip() == "1"
        if action != "status" and enabled != (action == "on"):
            raise RuntimeError("后背供电使能回读失败")
        return {"configured": True, "enabled": enabled}


if __name__ == "__main__":
    try:
        print(json.dumps(control(sys.argv[1])))
    except Exception as exc:
        print(json.dumps({"error": str(exc)}))
        sys.exit(1)
