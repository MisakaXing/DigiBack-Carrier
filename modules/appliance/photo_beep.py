"""Pulse the R414 carrier's active buzzer on GPIO3_D0 (CN16.101)."""
import configparser
import fcntl
from pathlib import Path
import sys
import time


PULSES = {"tapSound": (.028,), "rawSound": (.08,), "renderSound": (.05, .05),
          "readySound": (.035, .07), "captureErrorSound": (.13, .07, .07),
          "bootSound": (.12,), "wakeSound": (.085,)}


def boot_sound_enabled(path):
    prefs = configparser.ConfigParser(interpolation=None)
    try:
        with path.open(encoding="utf-8-sig") as file:
            prefs.read_file(file)
        return (prefs.getboolean("General", "captureSound", fallback=True)
                and prefs.getboolean("General", "bootSound", fallback=True))
    except FileNotFoundError:
        return True
    except (OSError, UnicodeError, ValueError, configparser.Error) as error:
        print(f"phaseone_linux_boot_beep_preference_error: {error}", file=sys.stderr)
        return False


def beep(event):
    compatible = Path("/proc/device-tree/compatible")
    if not compatible.exists():
        return False
    ids = compatible.read_bytes().split(b"\0")
    if b"rockchip,rk3566" not in ids or not any(b"tspi" in board for board in ids):
        return False
    root = Path("/sys/class/gpio")
    banks = [chip for chip in root.glob("gpiochip*") if (chip / "label").read_text().strip() == "gpio3"]
    if len(banks) != 1 or int((banks[0] / "ngpio").read_text()) <= 24:
        raise RuntimeError("未找到 GPIO3_D0")
    number = int((banks[0] / "base").read_text()) + 24
    line = root / f"gpio{number}"
    with open("/run/phaseone-buzzer.lock", "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if not line.exists():
            (root / "export").write_text(str(number))
        if (line / "active_low").read_text().strip() != "0":
            raise RuntimeError("GPIO3_D0 极性不符")
        direction = line / "direction"
        try:
            for index, pulse in enumerate(PULSES[event]):
                if index:
                    time.sleep(0.045)
                direction.write_text("high")
                time.sleep(pulse)
                direction.write_text("low")
        finally:
            direction.write_text("low")
    return True


if __name__ == "__main__":
    event = sys.argv[1] if len(sys.argv) > 1 else "rawSound"
    if event == "bootSound" and len(sys.argv) > 2 and not boot_sound_enabled(Path(sys.argv[2])):
        print("phaseone_linux_boot_beep_disabled")
        sys.exit(0)
    if beep(event) and event == "bootSound":
        print("phaseone_linux_boot_beep_complete")
