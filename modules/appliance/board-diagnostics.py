#!/usr/bin/env python3
"""R414 production diagnostics. Emit JSON lines for the Qt wizard."""
import base64
import contextlib
import ctypes
from datetime import datetime
import fcntl
import io
import stat
import json
import mmap
import os
from pathlib import Path
import re
import select
import signal
import struct
import subprocess
import sys
import tempfile
import time
import uuid

# The release verifier checks the exact file manifest, including on startup.
sys.dont_write_bytecode = True
import battery_adc
import photo_beep
import photo_storage
import port_power

POWER_NAME = "rk805 pwrkey"
KEY_POWER = 116
EVIOCGRAB = 0x40044590
STORAGE_LOCK = "/run/phaseone-storage.lock"

def emit(**row):
    print(json.dumps(row, ensure_ascii=False), flush=True)

# The helper is single-threaded. Keep the evidence gathered before a probe fails.
observations = {}


def timestamp():
    return datetime.now().astimezone().isoformat(timespec="milliseconds")


def read(path):
    try:
        value = Path(path).read_text(errors="replace").strip()
        if str(path) == "/proc/meminfo":
            value = value.partition("\n")[0]
        observations[str(path)] = value
        return value
    except OSError as error:
        observations[str(path)] = {"error": str(error)}
        return ""

def run(*args, timeout=4, env=None):
    return subprocess.check_output(args, text=True, timeout=timeout, stderr=subprocess.PIPE, env=env)


def screen_is_awake():
    # With DPMS disabled, xset reports no "Monitor is" line.
    output = run("xset", "q", env=dict(os.environ, LC_ALL="C"))
    asleep = {"Monitor is Off", "Monitor is in Standby", "Monitor is in Suspend"}
    return not any(line.strip() in asleep for line in output.splitlines())

def power_device():
    for event in Path("/sys/class/input").glob("event*"):
        if read(event/"device/name") == POWER_NAME:
            return Path("/dev/input")/event.name
    raise RuntimeError("未找到 RK809 电源键输入设备")


class XSyncValue(ctypes.Structure):
    _fields_ = [("high", ctypes.c_int), ("low", ctypes.c_uint)]


class XSyncSystemCounter(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("counter", ctypes.c_ulong),
                ("resolution", XSyncValue)]


class X11Screen:
    def __init__(self):
        self.x11 = ctypes.CDLL("libX11.so.6")
        self.xext = ctypes.CDLL("libXext.so.6")
        self.x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        self.x11.XOpenDisplay.restype = ctypes.c_void_p
        self.x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
        self.xext.XSyncInitialize.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int)]
        self.xext.XSyncListSystemCounters.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
        self.xext.XSyncListSystemCounters.restype = ctypes.POINTER(XSyncSystemCounter)
        self.xext.XSyncFreeSystemCounterList.argtypes = [ctypes.POINTER(XSyncSystemCounter)]
        self.xext.XSyncFreeSystemCounterList.restype = None
        self.xext.XSyncQueryCounter.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.POINTER(XSyncValue)]
        self.xext.DPMSInfo.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint16), ctypes.POINTER(ctypes.c_ubyte)]
        self.display = self.x11.XOpenDisplay(None)
        if not self.display:
            raise RuntimeError("无法连接 X11 显示服务")
        try:
            self.idle_counter = self.find_idle_counter()
        except RuntimeError:
            self.close()
            raise

    def find_idle_counter(self):
        major, minor = ctypes.c_int(), ctypes.c_int()
        if not self.xext.XSyncInitialize(self.display, ctypes.byref(major), ctypes.byref(minor)):
            raise RuntimeError("X11 不支持同步计时")
        count = ctypes.c_int()
        counters = self.xext.XSyncListSystemCounters(self.display, ctypes.byref(count))
        if counters:
            try:
                for i in range(count.value):
                    if counters[i].name == b"IDLETIME":
                        return counters[i].counter
            finally:
                self.xext.XSyncFreeSystemCounterList(counters)
        raise RuntimeError("X11 未提供输入活动计时")

    def idle_seconds(self):
        value = XSyncValue()
        if not self.xext.XSyncQueryCounter(self.display, self.idle_counter, ctypes.byref(value)):
            raise RuntimeError("无法读取 X11 空闲时间")
        return max(0, value.high << 32 | value.low) / 1000

    def awake(self):
        level, enabled = ctypes.c_uint16(), ctypes.c_ubyte()
        if not self.xext.DPMSInfo(self.display, ctypes.byref(level), ctypes.byref(enabled)):
            raise RuntimeError("无法读取 X11 屏幕状态")
        return not enabled.value or level.value == 0

    def set_awake(self, awake):
        if awake:
            run("xset", "dpms", "force", "on")
        else:
            run("xset", "+dpms", "dpms", "0", "0", "0", "dpms", "force", "off")

    def close(self):
        self.x11.XCloseDisplay(self.display)


@contextlib.contextmanager
def grab_touch_panels(sys_input=Path("/sys/class/input"), dev_input=Path("/dev/input")):
    # The X server processes touch before Qt receives it. Grab only the Goodix
    # endpoints before blanking so they cannot reset DPMS while the screen sleeps.
    # Closing the descriptors releases all grabs, including on helper exit.
    with contextlib.ExitStack() as panels:
        grabbed = False
        for event in sorted(sys_input.glob("event*")):
            try:
                name = (event / "device/name").read_text(errors="replace")
            except FileNotFoundError:
                continue
            if "goodix" not in name.casefold():
                continue
            stream = panels.enter_context((dev_input / event.name).open("rb", buffering=0))
            fcntl.ioctl(stream.fileno(), EVIOCGRAB, 1)
            grabbed = True
        if not grabbed:
            raise RuntimeError("未找到 Goodix 触摸设备")
        yield


class TouchWakeGuard:
    def __init__(self, display, take_input=grab_touch_panels, clock=time.monotonic):
        self.display, self.take_input, self.clock = display, take_input, clock
        self.grab = contextlib.ExitStack()
        self.on = None
        self.set_timeout(0)

    def set_timeout(self, seconds):
        self.timeout = seconds
        self.since = self.clock()

    def observe(self, on):
        if on == self.on:
            return
        if on and self.on is False:
            self.grab.close()
            self.since = self.clock()
        self.on = on
        emit(event="display-state", screen_on=on)

    def sleep(self, automatic=False):
        awake = self.display.awake()
        self.observe(awake)
        if not awake:
            return
        with contextlib.ExitStack() as acquired:
            acquired.enter_context(self.take_input())
            if automatic and self.display.idle_seconds() < self.timeout:
                return
            self.display.set_awake(False)
            if not self.display.awake():
                self.grab = acquired.pop_all()
                self.observe(False)

    def poll(self):
        awake = self.display.awake()
        self.observe(awake)
        if (awake and self.timeout and self.clock() - self.since >= self.timeout
                and self.display.idle_seconds() >= self.timeout):
            self.sleep(automatic=True)

    def close(self):
        try:
            if self.on is False:
                self.display.set_awake(True)
        finally:
            self.grab.close()
            self.display.close()


def power_events():
    with power_device().open("rb", buffering=0) as stream:
        fcntl.ioctl(stream.fileno(), EVIOCGRAB, 1)
        emit(event="power-ready")
        fmt = struct.Struct("@llHHi")
        pressed = None
        commands = sys.stdin.fileno()
        buffer = b""
        guard = None
        try:
            while True:
                sources, _, _ = select.select([stream, commands], [], [], .25 if guard else None)
                try:
                    if commands in sources:
                        data = os.read(commands, 4096)
                        if not data:
                            break
                        buffer += data
                        while b"\n" in buffer:
                            line, buffer = buffer.split(b"\n", 1)
                            command, _, value = line.partition(b" ")
                            if command == b"screen-guard":
                                if guard is None:
                                    run("xset", "+dpms", "dpms", "0", "0", "0")
                                    guard = TouchWakeGuard(X11Screen())
                                guard.set_timeout(int(value))
                            elif command == b"screen-normal":
                                if guard:
                                    previous = guard
                                    guard = None
                                    previous.close()
                                    emit(event="display-state", screen_on=True)
                                if int(value):
                                    run("xset", "+dpms", "dpms", "0", "0", value.decode())
                                else:
                                    run("xset", "-dpms")
                            elif command == b"screen-off":
                                if guard is None:
                                    raise RuntimeError("触摸屏未准备就绪")
                                guard.sleep()
                    if guard:
                        guard.poll()
                except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
                    if guard:
                        with contextlib.suppress(OSError, RuntimeError, subprocess.SubprocessError):
                            guard.close()
                        guard = None
                    emit(event="screen-guard-error", detail=str(error))
                if stream not in sources:
                    continue
                raw = stream.read(32 * fmt.size)
                if not raw:
                    break
                for _, _, kind, code, state in fmt.iter_unpack(raw):
                    if kind != 1 or code != KEY_POWER:
                        continue
                    if state == 1:
                        pressed = time.monotonic()
                    elif state == 0 and pressed is not None:
                        duration = time.monotonic() - pressed
                        pressed = None
                        if duration < 1.2:
                            emit(event="power-key", screen_on=screen_is_awake())
        finally:
            if guard:
                guard.close()

def sd_state():
    return photo_storage.status().get("sd", {})

def back_nodes():
    return [str(Path("/dev")/p.name) for p in Path("/sys/bus/firewire/devices").glob("fw*")
            if re.fullmatch(r"fw\d+",p.name) and read(p/"is_local") == "0" and (Path("/dev")/p.name).exists()]

def readiness():
    sd = sd_state()
    emit(event="ready", sd_present=bool(sd.get("present")), sd_ready=bool(sd.get("ready")),
         back_present=bool(back_nodes()),
         hdmi_present=any(read(port/"status")=="connected" for port in hdmi_ports()))

def report(name, fn):
    observations.clear()
    started = timestamp()
    try:
        status, detail = fn()
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
        status, detail = "fail", str(error)
        if isinstance(error, subprocess.CalledProcessError):
            observations["command_error"] = {"exit_code": error.returncode,
                "stdout": (error.stdout or "")[-8192:], "stderr": (error.stderr or "")[-8192:]}
    emit(event="result", name=name, status=status, detail=detail, started_at=started,
         measured_at=timestamp(), measurements=observations)

def probe_label(value, unavailable="未读到设备"):
    return ("pass",value) if value else ("fail",unavailable)

def i2c_bound(device):
    path = Path("/sys/bus/i2c/devices")/device
    name=read(path/"name")
    driver=(path/"driver").is_symlink()
    observations.update(bus_address=device, chip=name, driver=(path/"driver").resolve().name if driver else None)
    return probe_label(f"{device} · {name} · 驱动已绑定" if name and driver else "",
                       f"{device} {name or '未枚举'} · 驱动未绑定")

def adc_register(reg, count=1, signed=False):
    value = battery_adc.read(reg, count, signed=signed)
    observations.setdefault("BQ25792", {})[f"0x{reg:02X}"] = {
        "raw_hex": value.to_bytes(count, "big", signed=signed).hex(), "value": value}
    return value


def charger_ic():
    battery_adc.check_chip()
    part=adc_register(0x48)
    faults=adc_register(0x20,2)
    return ("pass" if faults==0 else "fail",f"I²C5 / 0x6B · ID 0x{part:02X} · 故障 0x{faults:04X}")

def protocol_chip():
    data = battery_adc.protocol_reading()
    observations.update(data)
    return ("pass" if data["raw"] is not None else "skip", data["label"])


def firewire_power():
    state = port_power.control("status")
    observations.update(state)
    if not state.get("configured"):
        return "fail", "C7 尚未配置"
    return "pass", "C7 回读 "+("开启" if state.get("enabled") else "关闭")


def battery():
    mv=adc_register(0x3B,2)
    ma=adc_register(0x33,2,signed=True)
    vsys=adc_register(0x3D,2)
    observations.update(battery_mv=mv, battery_ma=ma, system_mv=vsys)
    return ("pass" if 8000<=mv<=13300 and vsys>0 else "fail",
            f"公共电池母线 {mv/1000:.3f} V · {ma:+d} mA · 系统 {vsys/1000:.3f} V")

def adapter():
    observations.clear()
    # Serialize the snapshot with the production battery sampler.
    with open("/run/phaseone-battery-adc.lock", "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        pd = battery_adc.protocol_reading()
        observations["CH224A"] = pd
        try:
            battery_adc.check_chip()
            status = adc_register(0x1b)
            stage = adc_register(0x1c)
            mv = adc_register(0x35, 2)
            ibus = adc_register(0x31, 2, signed=True)
            ibat = adc_register(0x33, 2, signed=True)
            flags = adc_register(0x20, 2)
        except (RuntimeError, OSError, subprocess.SubprocessError) as error:
            emit(event="charger", connected=False, ok=False, pd_ok=False, protocol=pd["label"],
                 detail=str(error), measurements=observations, measured_at=timestamp())
            return
    connected = bool(status & battery_adc.CHARGER_INPUT_MASK)
    phase = stage >> 5
    state, charging = battery_adc.charge_state(connected, phase, ibat)
    observations.update(input_mv=mv, input_ma=ibus, battery_ma=ibat, charge_phase=phase,
                        charging=charging, power_good=bool(status & 8), fault_flags=flags)
    emit(event="charger", connected=connected, state=state, protocol=pd["label"],
         detail=f"{state} · {mv/1000:.2f} V · {ibus:+d} mA · {pd['label']}",
         ok=connected and mv>=4400 and flags==0 and bool(status&8) and phase in (1,2,3,4,6,7),
         pd_ok=connected and pd["raw"] is not None, measurements=observations, measured_at=timestamp())


def volume_check(medium):
    with photo_storage.open_volume(medium,writable=True) as (mount, fd):
        folder=mount/"photo"
        if folder.is_symlink() or folder.stat().st_dev!=os.fstat(fd).st_dev:
            raise RuntimeError("照片目录已更换")
        payload=os.urandom(65536)
        with tempfile.NamedTemporaryFile(prefix=".diagnostic-",dir=folder) as output:
            output.write(payload)
            output.flush()
            os.fsync(output.fileno())
            if Path(output.name).read_bytes()!=payload:
                raise RuntimeError("写入后读回不一致")
        observations.update(medium=medium, mount=str(mount), bytes_verified=len(payload), fsync=True)
        return "pass","64 KiB 写入、同步并读回校验通过"


REPORT_DIRECTORY = "Test_Results"
REPORT_LIMIT = 512 * 1024


@contextlib.contextmanager
def report_directory(medium, writable=False):
    if medium not in ("internal", "sd"):
        raise ValueError("未知存储位置")
    with photo_storage.open_volume(medium, writable=writable) as (mount, volume_fd):
        if writable:
            with contextlib.suppress(FileExistsError):
                os.mkdir(REPORT_DIRECTORY, dir_fd=volume_fd)
        flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
        folder_fd = os.open(REPORT_DIRECTORY, flags, dir_fd=volume_fd)
        try:
            if os.fstat(folder_fd).st_dev != os.fstat(volume_fd).st_dev:
                raise RuntimeError("报告目录不在所选存储")
            yield mount / REPORT_DIRECTORY, folder_fd, volume_fd
        finally:
            os.close(folder_fd)


def list_reports():
    for medium in ("internal", "sd"):
        try:
            with report_directory(medium) as (_, fd, _volume):
                for name in os.listdir(fd):
                    if name.startswith(".") or Path(name).suffix.lower() not in (".json", ".pdf"):
                        continue
                    try:
                        info = os.stat(name, dir_fd=fd, follow_symlinks=False)
                    except FileNotFoundError:
                        continue
                    if stat.S_ISREG(info.st_mode):
                        match = re.match(r"DigiBack-Test-(\d{8}-\d{6})-", name)
                        try:
                            date = datetime.strptime(match[1], "%Y%m%d-%H%M%S") if match else None
                        except ValueError:
                            date = None
                        severity = "skip"
                        counts = {}
                        if name.lower().endswith(".json"):
                            try:
                                with os.fdopen(os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=fd), "rb") as entry:
                                    if not stat.S_ISREG(os.fstat(entry.fileno()).st_mode):
                                        continue
                                    data = entry.read(REPORT_LIMIT + 1)
                                if len(data) > REPORT_LIMIT:
                                    raise ValueError("报告过大")
                                saved = json.loads(data)
                                date = validate_report(saved)
                                counts = {key: sum(r["status"] == key for r in saved["results"])
                                          for key in ("pass", "skip", "fail")}
                                severity = "fail" if counts["fail"] else "skip" if counts["skip"] else "pass"
                            except (OSError, ValueError, RecursionError):
                                severity = "unreadable"
                        emit(event="report-entry", severity=severity, counts=counts, medium=medium, name=name,
                             date=(date or datetime.fromtimestamp(info.st_mtime)).isoformat())
        except FileNotFoundError:
            continue
        except (OSError, RuntimeError):
            emit(event="report-unavailable", medium=medium)


def legacy_report(fd):
    import ctypes as c
    try:
        pdf = c.CDLL("libpoppler-glib.so.8")
        glib = c.CDLL("libglib-2.0.so.0")
        gobject = c.CDLL("libgobject-2.0.so.0")
    except OSError as error:
        raise RuntimeError("PDF 阅读组件不可用") from error
    # Poppler resolves this URI in the diagnostic helper while the descriptor is open.
    pdf.poppler_document_new_from_file.argtypes = (c.c_char_p, c.c_char_p, c.c_void_p)
    pdf.poppler_document_new_from_file.restype = c.c_void_p
    pdf.poppler_document_get_n_pages.argtypes = (c.c_void_p,)
    pdf.poppler_document_get_page.argtypes = (c.c_void_p, c.c_int)
    pdf.poppler_document_get_page.restype = c.c_void_p
    pdf.poppler_page_get_text.argtypes = (c.c_void_p,)
    pdf.poppler_page_get_text.restype = c.c_void_p
    glib.g_free.argtypes = gobject.g_object_unref.argtypes = (c.c_void_p,)
    doc = pdf.poppler_document_new_from_file(f"file:///proc/self/fd/{fd}".encode(), None, None)
    if not doc:
        raise ValueError("无法打开这份 PDF 报告")
    paragraphs = []
    try:
        pages = pdf.poppler_document_get_n_pages(doc)
        if pages > 64:
            raise ValueError("PDF 报告页数超出可预览范围")
        for index in range(pages):
            page = pdf.poppler_document_get_page(doc, index)
            if not page:
                continue
            try:
                text = pdf.poppler_page_get_text(page)
                if text:
                    try:
                        paragraphs.append(c.string_at(text).decode("utf-8", "replace"))
                    finally:
                        glib.g_free(text)
            finally:
                gobject.g_object_unref(page)
    finally:
        gobject.g_object_unref(doc)
    detail = "\n\n".join(paragraphs).strip()
    if not detail:
        raise ValueError("这份 PDF 没有可读取的文字")
    return detail[:REPORT_LIMIT]


def load_report(medium, name):
    suffix = Path(name).suffix.lower()
    if not name or name.startswith(".") or Path(name).name != name or suffix not in (".json", ".pdf"):
        raise ValueError("报告文件名无效")
    with report_directory(medium) as (_, folder_fd, _volume):
        flags = os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW | os.O_CLOEXEC
        with os.fdopen(os.open(name, flags, dir_fd=folder_fd), "rb") as source:
            info = os.fstat(source.fileno())
            if not stat.S_ISREG(info.st_mode) or info.st_dev != os.fstat(folder_fd).st_dev:
                raise ValueError("报告文件无效")
            if suffix == ".pdf":
                if info.st_size > 8 * 1024**2:
                    raise ValueError("PDF 报告过大")
                return {"text": legacy_report(source.fileno())}
            payload = source.read(REPORT_LIMIT + 1)
            if len(payload) > REPORT_LIMIT:
                raise ValueError("JSON 报告过大")
            report = json.loads(payload)
    validate_report(report)
    return {"report": report}


def validate_report(report):
    if not isinstance(report, dict) or not isinstance(report.get("finished_at"), str):
        raise ValueError("报告数据无效")
    finished = datetime.fromisoformat(report["finished_at"])
    rows = report.get("results")
    if (not isinstance(rows, list) or not 1 <= len(rows) <= 128 or
            any(not isinstance(row, dict) or
                any(not isinstance(row.get(key), str) for key in ("name", "status", "detail", "group")) or
                row["status"] not in ("pass", "fail", "skip") or
                row["group"] not in ("board", "manual", "external") for row in rows)):
        raise ValueError("报告检测记录无效")
    return finished


def save_report(report):
    finished = validate_report(report)
    release = Path(__file__).resolve().parents[2]
    manifest = json.loads((release / "manifest.json").read_text())
    totals = {state: sum(row["status"] == state for row in report["results"]) for state in ("pass", "skip", "fail")}
    payload = (json.dumps(dict(report, schema_version=2, version=manifest["release"], summary=totals),
                          ensure_ascii=False, indent=2) + "\n").encode()
    if len(payload) > REPORT_LIMIT:
        raise ValueError("报告数据过大")
    filename = f"DigiBack-Test-{finished:%Y%m%d-%H%M%S}-{uuid.uuid4().hex[:12]}.json"
    with open(STORAGE_LOCK, "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        with report_directory("internal", writable=True) as (folder, report_fd, volume_fd):
            temporary = "." + filename + ".tmp"
            flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC
            with os.fdopen(os.open(temporary, flags, 0o600, dir_fd=report_fd), "wb") as output:
                published = False
                try:
                    output.write(payload)
                    output.flush()
                    os.fsync(output.fileno())
                    os.rename(temporary, filename, src_dir_fd=report_fd, dst_dir_fd=report_fd)
                    published = True
                    os.fsync(report_fd)
                    os.fsync(volume_fd)
                except BaseException:
                    if published:
                        with contextlib.suppress(OSError):
                            os.unlink(filename, dir_fd=report_fd)
                    raise
                finally:
                    with contextlib.suppress(FileNotFoundError):
                        os.unlink(temporary, dir_fd=report_fd)
    return folder / filename


def rtc_clock(devices):
    names = []
    for device in devices:
        name = read(device/"name") or device.name
        date, clock = read(device/"date"), read(device/"time")
        if not date or not clock:
            return "fail", f"{name} · 无法读取时间"
        try:
            datetime.strptime(f"{date} {clock}", "%Y-%m-%d %H:%M:%S")
        except ValueError:
            return "fail", f"{name} · 日期或时间无效"
        names.append(f"{name} · {date} {clock}")
    return "pass", " / ".join(names)

def dsi_panel():
    connectors = {p.name: read(p/"status") for p in Path("/sys/class/drm").glob("card*-DSI-*")}
    brightness = {p.name: read(p/"actual_brightness") for p in Path("/sys/class/backlight").glob("*")}
    good = "connected" in connectors.values() and any(v.isdigit() for v in brightness.values())
    detail = [f"{name} {state}" for name, state in connectors.items()]
    detail.extend(f"{name} PWM {level}" for name, level in brightness.items())
    return ("pass" if good else "fail", " · ".join(detail) or "未枚举 DSI 与背光设备")


def board(include_sd, viewer="", include_hdmi=False):
    probes=[
        ("CPU 与内存",cpu_memory),
        ("DSI 与背光",dsi_panel),
        ("触摸 I²C1 / GT911",lambda:next((i2c_bound(x) for x in ("1-005d","1-0014")
                                         if (Path("/sys/bus/i2c/devices")/x/"driver").is_symlink()),
                                        ("fail","GT911 驱动未绑定"))),
        ("RK809 电源管理",lambda:i2c_bound("0-0020")),
        ("核心板调压芯片",lambda:i2c_bound("0-001c")),
        ("BQ25792 充电芯片",charger_ic),("CH224A 协议寄存器",protocol_chip),("电池 ADC",battery),("机内存储 / eMMC",lambda:volume_check("internal")),
        ("PCIe / VT6315N",firewire_bridge),
        ("火线 12 V 使能",firewire_power),
        ("USB Wi-Fi",wifi),
        ("USB OTG",usb_otg),
        ("USB 主机",lambda:probe_label(" · ".join(p.name+" "+read(p/"product") for p in sorted(Path("/sys/bus/usb/devices").glob("usb*"))))),
        ("Mali GPU",lambda:gpu(viewer)),
        ("系统温度",system_temperature),
        ("电源键设备",lambda:probe_label(str(power_device()))),
    ]
    emit(event="plan", names=[name for name, _ in probes]+["RTC 时钟", "HDMI / DDC", "SD 卡 / SDMMC0"])
    for name, check in probes:
        report(name,check)
    if include_hdmi:
        report("HDMI / DDC",hdmi)
    else:
        emit(event="result", name="HDMI / DDC", status="skip", detail="本次未选")
    rtc_devices = sorted(device for device in Path("/sys/class/rtc").glob("rtc*") if re.fullmatch(r"rtc[0-9]+", device.name))
    report("RTC 时钟", lambda: rtc_clock(rtc_devices) if rtc_devices else ("fail", "未枚举 RTC 时钟"))
    if include_sd:
        report("SD 卡 / SDMMC0",lambda:volume_check("sd"))
    else:
        emit(event="result", name="SD 卡 / SDMMC0", status="skip", detail="本次未选")
    inventory = []
    for bus, fields in (("i2c", ("name", "modalias")), ("pci", ("vendor", "device", "current_link_speed")),
                        ("usb", ("idVendor", "idProduct", "product", "speed")),
                        ("mmc", ("name", "type", "manfid", "oemid"))):
        for node in sorted((Path("/sys/bus")/bus/"devices").glob("*")):
            attributes = {field: read(node/field) for field in fields if (node/field).is_file()}
            if attributes:
                driver = node/"driver"
                inventory.append(dict(bus=bus, address=node.name, attributes=attributes,
                                      driver=driver.resolve().name if driver.is_symlink() else None))
    emit(event="inventory", devices=inventory)
    emit(event="done")

def firewire_bridge(sysroot=Path("/sys"), devroot=Path("/dev")):
    pci_root = sysroot / "bus/pci/devices"
    try:
        controllers = list(pci_root.iterdir())
    except OSError:
        return "fail", "无法读取 PCIe 枚举状态"
    detail = "未枚举 VT6315N (1106:3403)"
    matched = bound = incomplete = False
    for p in controllers:
        vendor, model = read(p/"vendor"), read(p/"device")
        if not vendor or not model:
            incomplete = True
            continue
        if (vendor, model) != ("0x1106", "0x3403"):
            continue
        matched = True
        if (p/"driver").resolve().name != "firewire_ohci":
            continue
        bound = True
        for node in (sysroot/"bus/firewire/devices").glob("fw*"):
            if (not re.fullmatch(r"fw[0-9]+", node.name) or
                    p.resolve() not in node.resolve().parents or read(node/"is_local") != "1"):
                continue
            dev = devroot / node.name
            if dev.is_char_device() and os.access(dev, os.R_OK | os.W_OK):
                return "pass", f"{p.name} · firewire_ohci · {node.name}"
    if bound:
        detail = "火线桥已绑定驱动，但本地设备节点不可用"
    elif matched:
        detail = "已枚举火线桥，但 OHCI 驱动未就绪"
    elif incomplete:
        detail = "无法确认全部 PCIe 设备标识"
    return "fail", detail


def cpu_memory():
    rows = read("/proc/meminfo").splitlines()
    if not rows or not re.fullmatch(r"MemTotal:\s*[1-9]\d*\s+kB", rows[0]) or not os.cpu_count():
        return "fail", "无法读取处理器或物理内存容量"
    return "pass", f"{os.cpu_count()} 核 · {rows[0]}"


def system_temperature(root=Path("/sys/class/thermal")):
    valid, failed = [], []
    for zone in sorted(root.glob("thermal_zone*")):
        kind, raw = read(zone/"type") or zone.name, read(zone/"temp")
        try:
            value = int(raw)
            if not -40000 <= value <= 150000:
                raise ValueError()
        except ValueError:
            failed.append(kind)
        else:
            valid.append(f"{kind} {value/1000:g} °C")
    if failed:
        return "fail", "无法读取有效温度：" + "、".join(failed)
    return probe_label(" · ".join(valid), "未枚举温度传感器")


def usb_otg(root=Path("/sys/class/udc")):
    labels = {"not attached": "未接主机", "powered": "已供电", "attached": "已连接",
              "default": "默认态", "addressed": "已分配地址", "configured": "已配置", "suspended": "已挂起",
              "reconnecting": "重新连接中", "unauthenticated": "未授权"}
    good, invalid = [], []
    for p in sorted(root.glob("*")):
        state = read(p/"state")
        if state in labels:
            good.append(f"{p.name} · {labels[state]}")
        else:
            invalid.append(p.name)
    if invalid:
        return "fail", "控制器状态无法确认：" + "、".join(invalid)
    return probe_label(" / ".join(good), "未枚举 USB OTG 控制器")


def wifi():
    for p in Path("/sys/bus/usb/devices").glob("*"):
        if (read(p/"idVendor"),read(p/"idProduct"))==("0bda","c812"):
            interfaces=[i.name for i in Path("/sys/class/net").glob("*") if (i/"phy80211").exists()
                        and p.resolve() in (i/"device").resolve().parents]
            observations.update(chip="RTL8812CU", interfaces=interfaces)
            return probe_label("RTL8812CU · "+", ".join(interfaces) if interfaces else "", "模块已枚举，未建立无线接口")
    return "fail","未枚举 RTL8812CU USB 模块"

def hdmi_ports():
    return list(Path("/sys/class/drm").glob("card*-HDMI-*"))

def hdmi():
    for p in hdmi_ports():
        if read(p/"status")=="connected":
            edid = (p/"edid").read_bytes()
            observations.update(connector=p.name, edid_hex=edid.hex(), modes=read(p/"modes").splitlines())
            return probe_label("已读取显示器 EDID" if edid else "", "已接入但读不到 EDID")
    return "fail","检测期间没有 HDMI 显示器连接"

def gpu(viewer):
    nodes=" · ".join(p.name for p in Path("/sys/class/drm").glob("renderD*"))
    if not nodes:
        return "fail","无 DRM 渲染节点"
    if not viewer:
        return "skip",nodes+" · 尚未执行显影样例"
    with tempfile.TemporaryDirectory(prefix="phaseone-gpu-diagnostic-",dir="/dev/shm") as directory:
        rows=run(viewer,"--self-test",directory,timeout=32).splitlines()
        report=json.loads(rows[-1])
        checks=report.get("checks",[])
        renders=report.get("renders",[])
        renderer=renders[0].get("renderer") if renders else None
        observations["render_test"] = report
        if report.get("event")!="self_test_passed" or not checks or not renderer:
            raise RuntimeError("GPU 显影样例未返回完整结果")
        return "pass",f"{renderer} · {len(checks)} 项显影样例"

def analyze_raw(folder):
    from PIL import Image
    meta=json.loads((folder/"meta.json").read_text())
    trace=json.loads((folder/"capture.json").read_text())
    w,h=meta["raw_width"],meta["raw_height"]
    packets=trace["image_packets"]
    raw=folder/"sensor-u16le.bin"
    if not trace.get("complete") or not trace.get("cleanup_ok") or raw.stat().st_size!=w*h*2 or packets<=0:
        raise RuntimeError("RAW 长度、包数或接收收尾异常")
    x,y,width,height=meta["crop"]
    step=max(1,max(width,height)//560)
    with raw.open("rb") as file, mmap.mmap(file.fileno(),0,access=mmap.ACCESS_READ) as data:
        if all(z.count(0)==len(z) for z in (data[n:n+1048576] for n in range(0,len(data),1048576))):
            raise RuntimeError(f"完整接收 {packets} 个图像包，但原始像素全零")
        samples=[struct.unpack_from("<H",data,2*(yy*w+xx))[0]
                 for yy in range(y,y+height,step) for xx in range(x,x+width,step)]
    values=sorted(samples)
    low,high=values[len(values)//100],values[98*len(values)//100]
    if high<=low:
        raise RuntimeError("RAW 数据无可用亮度变化，请确认镜头盖和曝光后重试")
    image=Image.frombytes("L",(len(range(x,x+width,step)),len(range(y,y+height,step))),
                          bytes(max(0,min(255,(n-low)*255//(high-low))) for n in samples))
    buffer=io.BytesIO();image.save(buffer,"JPEG",quality=86)
    emit(event="raw", packets=packets, size=raw.stat().st_size, width=width, height=height,
         measurements={"packets": packets, "bytes": raw.stat().st_size, "sensor_width": w, "sensor_height": h,
                       "crop": meta["crop"], "sample_step": step, "p01": low, "p98": high,
                       "complete": trace["complete"], "cleanup_ok": trace["cleanup_ok"]},
         preview=base64.b64encode(buffer.getvalue()).decode())

def camera(cli):
    devices=[]
    for device in back_nodes():
        probe=json.loads(run(cli,"probe","--device",device,timeout=12))
        devices.extend(probe.get("devices",[]))
    candidates=[d for d in devices if d.get("recognized")]
    if len(candidates)!=1:
        raise RuntimeError("请只连接一台已识别的 Phase One 后背")
    return candidates[0]

def capture_failure(message, root):
    message=message.partition("; partial transport")[0]
    try:
        first=root/"frames"/"frame-000001"/"capture.json"
        trace=json.loads(first.read_text())
    except (OSError, ValueError):
        return message or "未收到完整 RAW"
    count=trace.get("image_packets",0)
    if "no new exposure counter" in message:
        return f"收到了 {count} 个图像包，曝光计数未增加。本次读出未确认为照片。"
    if "missing, duplicated or out-of-order" in message:
        return f"图像包缺失、重复或乱序。已接收 {count} 个图像包。\n{message}"
    return f"{message or '未收到完整 RAW'} · 已接收 {count} 个图像包"

def capture(cli):
    device=camera(cli)
    info=device.get("back_info") or {}
    detail=" · ".join(str(v) for v in (
        device.get("model"),device.get("serial"),"固件 "+str(info.get("firmware_version") or "未报告"),
        "FPGA "+str(info.get("fpga_version") or "未报告"),"Boot "+str(info.get("boot_version") or "未报告"),
        "PAVR "+str(info.get("pavr_version") or "未报告"),"计数 "+str(info.get("lifetime_captures", "—"))) if v)
    emit(event="result", name="后背型号与版本", status="pass" if info.get("firmware_version") or info.get("fpga_version") else "fail", detail=detail, measurements=device)
    with tempfile.TemporaryDirectory(prefix="phaseone-diagnostic-",dir="/dev/shm") as directory:
        root=Path(directory)
        if not device.get("supported"):
            try:
                identity=json.loads(run(cli,"calibration-identity","--device",device["device"],timeout=12))
                emit(event="result", name="机内校准身份",status="pass",
                     measurements=identity, detail=str(identity.get("identity",{}).get("length","—"))+" 字节（身份寄存器）")
            except (OSError, subprocess.SubprocessError, ValueError) as error:
                emit(event="result", name="机内校准身份", status="fail", detail=str(error))
            raise RuntimeError("此后背已识别，当前驱动未提供已验证的单张接收协议")
        iso=min(device.get("iso_values") or [50])
        args=[cli,"listen","--device",device["device"],"--iso",str(iso),"--output",str(root/"frames"),
              "--frames","1","--frame-timeout","15","--rearm-delay-ms","5000",
              "--calibration-dir",str(root/"calibration")]
        with subprocess.Popen(args,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as child:
            folder=None
            error=""
            try:
                for line in child.stdout:
                    try:
                        row=json.loads(line)
                    except ValueError:
                        continue
                    event=row.get("event")
                    if event=="calibration-ready":
                        b=row["calibration"]
                        valid=b.get("source")=="camera-dlacsr-download" and bool(b.get("sha256"))
                        emit(event="result",name="机内校准数据",status="pass" if valid else "fail",
                             measurements=b, detail=f"{b.get('identity',{}).get('length','—')} 字节 · SHA-256 {str(b.get('sha256',''))[:12]}")
                    elif event=="calibration-error":
                        emit(event="result",name="机内校准数据",status="fail",detail=row.get("error","校准读取失败"))
                    elif event=="armed":
                        emit(event="armed",iso=iso)
                    elif event=="receiving":
                        emit(event="receiving")
                    elif event=="frame_complete":
                        folder=Path(row["meta"]).parent
                    elif event=="error":
                        error=row.get("error","后背接收失败")
                if child.wait()!=0 or not folder:
                    raise RuntimeError(capture_failure(error,root))
            finally:
                if child.poll() is None:
                    child.terminate()
                    try:
                        child.wait(5)
                    except subprocess.TimeoutExpired:
                        child.kill();child.wait()
        analyze_raw(folder)

def main():
    def cancel(*_):
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM,cancel)
    name=sys.argv[1]
    try:
        if name=="power-events": power_events()
        elif name=="ready": readiness()
        elif name=="board":
            board("--sd" in sys.argv, next((a for a in sys.argv[2:] if not a.startswith("--")),""),
                  include_hdmi="--hdmi" in sys.argv)
        elif name=="charger": adapter()
        elif name=="beep":
            photo_beep.beep("renderSound")
            emit(event="beep")
        elif name=="capture": capture(sys.argv[2])
        elif name=="list-reports":
            list_reports()
        elif name=="read-report" and len(sys.argv)==4:
            emit(event="report-detail", **load_report(sys.argv[2], sys.argv[3]))
        elif name=="save-report":
            payload=sys.stdin.buffer.read(REPORT_LIMIT + 1)
            if len(payload)>REPORT_LIMIT:
                raise ValueError("报告数据过大")
            output=save_report(json.loads(payload))
            emit(event="report-saved", path=str(output))
        else: raise ValueError("诊断操作无效")
    except KeyboardInterrupt:
        return 130
    except (OSError,ValueError,RuntimeError,subprocess.SubprocessError) as error:
        emit(event="error",detail=str(error))
        return 1
    return 0

if __name__=="__main__":
    sys.exit(main())
