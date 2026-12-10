#!/usr/bin/env python3
"""JSON interface to Linux board information and NetworkManager."""
import argparse
import configparser
import contextlib
import fcntl
import ipaddress
import json
import os
import platform
import re
import string
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path


CHIP_ID = Path("/sys/module/rockchip_cpuinfo/parameters/id")
WIFI_USB = ("0bda", "c812")
DEFAULT_HOTSPOT_SSID = "DigiBack_Carrier"
OLD_HOTSPOT_SSIDS = {"DigiBack_Receiver", DEFAULT_HOTSPOT_SSID}
HOTSPOT_UUID = "978ac455-5c99-48bb-8f5f-71d357ec1f26"
SHARE_HOSTNAME = "db.link"
DEFAULT_HOTSPOT_CHANNEL = ("bg", 6)
HOTSPOT_BANDS = {"2.4": "bg", "5": "a"}
HOTSPOT_CHANNEL_ORDER = {"bg": (6, 1, 11), "a": (36, 40, 44, 48)}
HOTSPOT_LAST_CHANNEL_KEY = "digiback.last-hotspot-channel"
HOTSPOT_SETTINGS_LOCKED = "个人热点正在运行，请关闭热点后再修改设置"
HOTSPOT_RADIO_PROFILE = Path("/etc/phaseone/hotspot-radio.json")
NET_DEVICES = Path("/sys/class/net")
BLOCK_DEVICES = Path("/sys/class/block")
WIFI_LOCK = Path("/run/phaseone-wifi-settings.lock")
WIFI_INTENT = Path("/run/phaseone-wifi-station")
HOTSPOT_INTERFACE = Path("/run/phaseone-hotspot-interface")
HOTSPOT_DNS_CONF = Path("/etc/NetworkManager/dnsmasq-shared.d/digiback-share.conf")
PROFILES = Path("/etc/NetworkManager/system-connections")
RELEASE_MANIFEST = Path("/userdata/phaseone/app/current/manifest.json")
EXTERNAL_WIFI_STATUS = "无线接口已有其他连接，无法确认其模式；未更改连接"


def read(path):
    try:
        return Path(path).read_text(errors="replace").strip("\0 \t\n")
    except OSError:
        return ""

TIME_OFF = Path("/etc/phaseone/network-time.disabled")
TIME_POLICY = Path("/etc/systemd/system/ntpsec.service.d/70-phaseone-auto-time.conf")


def auto_time(data=None):
    if not TIME_POLICY.is_file():
        raise RuntimeError("系统时间服务尚未配置")
    if data is None:
        return {"enabled": not TIME_OFF.exists()}
    enable = data.get("enabled")
    if type(enable) is not bool:
        raise ValueError("时间同步设置无效")
    TIME_OFF.parent.mkdir(exist_ok=True, parents=True)
    def ctl(*args):
        try:
            proc = subprocess.run(["systemctl", *args], capture_output=True, text=True, timeout=5)
        except subprocess.TimeoutExpired:
            raise RuntimeError("时间服务未及时响应，请重试")
        if proc.returncode:
            raise RuntimeError("无法切换系统时间服务：" + proc.stderr.strip()[:140])
    # An explicit retry re-applies the service state even if the marker already matches.
    was_off = TIME_OFF.exists()
    try:
        if enable:
            TIME_OFF.unlink(missing_ok=True)
            ctl("start", "ntpsec.service")
            ctl("is-active", "--quiet", "ntpsec.service")
            ctl("--no-block", "start", "phaseone-wifi-time-sync.service")
        else:
            TIME_OFF.touch(mode=0o600, exist_ok=True)
            ctl("stop", "phaseone-wifi-time-sync.service", "ntpsec.service")
    except (OSError, RuntimeError):
        # Restore the stored intent and request reconciliation after partial failure.
        if was_off:
            TIME_OFF.touch(mode=0o600, exist_ok=True)
            recovery = ["stop", "phaseone-wifi-time-sync.service", "ntpsec.service"]
        else:
            TIME_OFF.unlink(missing_ok=True)
            recovery = ["start", "ntpsec.service", "phaseone-wifi-time-sync.service"]
        with contextlib.suppress(OSError, RuntimeError):
            ctl("--no-block", *recovery)
        raise
    return {"enabled": not TIME_OFF.exists()}


def set_system_clock(data):
    seconds = data.get("unix_seconds")
    if type(seconds) is not int or not 0 <= seconds <= (2**63 - 1) // 1_000_000_000:
        raise ValueError("系统日期或时间无效")
    time.clock_settime_ns(time.CLOCK_REALTIME, seconds * 1_000_000_000)
    return {"unix_seconds": seconds}


def integer(value):
    try:
        return int(value)
    except (ValueError, TypeError):
        return None


def chip_id_base36():
    raw = read(CHIP_ID)
    if not re.fullmatch(r"[0-9a-fA-F]{32}", raw):
        return None
    number = int(raw, 16)
    if number in (0, (1 << 128) - 1):
        return None
    alphabet = string.digits + string.ascii_uppercase
    digits = []
    while number:
        number, digit = divmod(number, 36)
        digits.append(alphabet[digit])
    return "".join(reversed(digits))



def device_serial():
    chip_id = chip_id_base36()
    return chip_id[-10:] if chip_id and len(chip_id) >= 10 else None


def factory_hotspot_ssid(serial):
    return f"{DEFAULT_HOTSPOT_SSID}_{serial[-4:]}" if serial else DEFAULT_HOTSPOT_SSID


def wireless_identity():
    base = {"model": "Realtek RTL8812CU", "usb_id": ":".join(WIFI_USB)}
    # Match the board module itself, not a secondary unrelated USB adapter.
    # A randomized interface MAC does not make the underlying driver disappear.
    try:
        interfaces = sorted(NET_DEVICES.iterdir())
    except OSError:
        return {"hardware_status": "无法读取无线硬件状态", "hardware_state": "unknown"}
    seen = False
    for iface in interfaces:
        if not (iface / "phy80211").exists():
            continue
        try:
            device = (iface / "device").resolve()
        except (OSError, RuntimeError):
            continue
        if (read(device.parent / "idVendor"), read(device.parent / "idProduct")) != WIFI_USB:
            continue
        seen = True
        mac = read(iface / "address")
        if read(iface / "addr_assign_type") == "0" and re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", mac):
            return {**base, "hardware_state": "present", "hardware_status": "已识别无线接口", "mac_address": mac.upper()}
    if seen:
        return {**base, "hardware_state": "present", "hardware_status": "已识别无线接口"}
    if usb_detected():
        return {**base, "hardware_state": "no_interface", "hardware_status": "USB 已识别，内核未提供无线接口"}
    if not Path("/sys/bus/usb/devices").is_dir():
        return {"hardware_status": "无法读取无线硬件状态", "hardware_state": "unknown"}
    return {"hardware_state": "not_detected", "hardware_status": "未检测到无线模块"}


def memory():
    values = {}
    for line in read("/proc/meminfo").splitlines():
        key, _, value = line.partition(":")
        parts = value.split()
        if len(parts) == 2 and parts[0].isdigit() and parts[1] == "kB":
            values[key] = int(parts[0]) * 1024
    total, available = values.get("MemTotal"), values.get("MemAvailable")
    swap_total, swap_free = values.get("SwapTotal"), values.get("SwapFree")
    return {
        "memory_total_bytes": total,
        "memory_used_bytes": max(0, total - available) if None not in (total, available) else None,
        "swap_total_bytes": swap_total,
        "swap_used_bytes": max(0, swap_total - swap_free) if None not in (swap_total, swap_free) else None,
    }


def emmc_identity():
    devices = [device for device in BLOCK_DEVICES.glob("mmcblk*")
               if re.fullmatch(r"mmcblk\d+", device.name) and read(device / "device/type") == "MMC"
               and read(device / "removable") != "1"]
    if len(devices) != 1:
        return None, {}

    device = devices[0]
    card = device / "device"
    sectors = integer(read(device / "size"))
    # EXT_CSD reports wear in 10% bands. Use the higher valid wear code of A and B.
    wear = [int(code, 16) for code in read(card / "life_time").split()[:2]
            if re.fullmatch(r"0x[0-9a-fA-F]{2}", code)]
    level = max((code for code in wear if 1 <= code <= 0x0b), default=0)
    remaining = [100 - level * 10, 110 - level * 10] if 1 <= level <= 0x0a else None
    reserve = {"0x01": "normal", "0x02": "warning", "0x03": "urgent"}
    return sectors * 512 if sectors and sectors > 0 else None, {
        "model": read(card / "name") or None,
        "remaining_percent": remaining,
        "life_exceeded": level == 0x0b,
        "reserve_state": reserve.get(read(card / "pre_eol_info")),
    }


def identity():
    compatible = read("/sys/firmware/devicetree/base/compatible").split("\0")
    if "rockchip,rk3566" in compatible:
        cpu = "Rockchip RK3566 · Cortex-A55"
    else:
        cpuinfo = read("/proc/cpuinfo")
        match = re.search(r"(?m)^model name\s*:\s*(.+)$", cpuinfo)
        cpu = match[1].strip() if match else platform.processor() or platform.machine()
    os_release = {}
    for line in read("/etc/os-release").splitlines():
        key, _, value = line.partition("=")
        os_release[key] = value.strip("\"'")
    try:
        release = json.loads(read(RELEASE_MANIFEST)).get("release")
    except (AttributeError, ValueError):
        release = None
    serial = device_serial()
    storage_capacity, emmc = emmc_identity()
    snapshot = {
        "serial_number": serial,
        "chip_id_source": "rockchip-otp" if serial else None,
        "cpu": cpu,
        "cpu_cores": os.cpu_count(),
        "memory_total_bytes": memory()["memory_total_bytes"],
        "storage_total_bytes": storage_capacity,
        "emmc": emmc,
        "os_version": os_release.get("PRETTY_NAME") or platform.system(),
        "app_version": release,
        "kernel_version": platform.release(),
        "board_model": read("/sys/firmware/devicetree/base/model") or None,
        "hotspot_default_ssid": factory_hotspot_ssid(serial),
    }
    if os.environ.get("PHASEONE_IDENTITY_STREAM") == "1":
        print(json.dumps(snapshot, ensure_ascii=False), flush=True)
    wireless = wireless_identity()
    connection = active_wifi_connection()
    if connection is not None:
        wireless["connection"] = connection
    snapshot["wireless"] = wireless
    return snapshot


def cpu_ticks():
    line = read("/proc/stat").partition("\n")[0].split()
    if not line or line[0] != "cpu" or len(line) < 9:
        return None
    fields = [int(value) for value in line[1:9]]
    # Guest time is already included in user/nice. Treat I/O wait as idle.
    return sum(fields), fields[3] + fields[4]


def cpu_percent(before, after):
    if before is None or after is None:
        return None
    total, idle = (current - previous for previous, current in zip(before, after))
    if total <= 0 or not 0 <= idle <= total:
        return None
    return round((total - idle) * 100 / total)


def gpu():
    base = Path("/sys/class/devfreq/fde60000.gpu")
    frequency = integer(read(base / "cur_freq"))
    # The Rockchip vendor devfreq load attribute emits busy percent with an '@' frequency.
    # Mainline Mali drivers may omit this attribute.
    match = re.fullmatch(r"(\d+)\s*(?:@\s*\d+\s*Hz)?", read(base / "load"))
    percent = int(match[1]) if match and int(match[1]) <= 100 else None
    return frequency, percent


def temperatures():
    results = []
    for zone in sorted(Path("/sys/class/thermal").glob("thermal_zone*")):
        name = read(zone / "type") or zone.name
        milli = integer(read(zone / "temp"))
        if milli is not None and -40000 <= milli <= 150000:
            results.append({"name": name, "celsius": milli / 1000})
    return results


def telemetry():
    before = cpu_ticks()
    time.sleep(.15)
    frequency, percent = gpu()
    uptime = read("/proc/uptime").split()
    load = read("/proc/loadavg").split()
    return {
        "cpu_percent": cpu_percent(before, cpu_ticks()),
        "cpu_frequency_hz": (integer(read("/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq")) or 0) * 1000 or None,
        "gpu_percent": percent,
        "gpu_frequency_hz": frequency,
        **memory(),
        "temperatures": temperatures(),
        "load_average": [float(value) for value in load[:3]],
        "uptime_seconds": int(float(uptime[0])) if uptime else None,
    }


def nmcli(*args, wait=5):
    try:
        result = subprocess.run(
            ["nmcli", "--colors", "no", "--wait", str(wait), *args], timeout=wait + 3,
            capture_output=True, text=True, errors="replace",
            env={**os.environ, "LC_ALL": "C.UTF-8"},
        )
    except FileNotFoundError:
        raise RuntimeError("未安装 NetworkManager 客户端 nmcli") from None
    except subprocess.TimeoutExpired:
        raise RuntimeError("无线操作超时") from None
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or "无线操作失败")
    return result.stdout.rstrip("\n")


def terse_fields(line):
    fields = [""]
    escaped = False
    for char in line:
        if escaped:
            fields[-1] += char
            escaped = False
        elif char == "\\":
            escaped = True
        elif char == ":":
            fields.append("")
        else:
            fields[-1] += char
    return fields


def nmcli_properties(output):
    # Multiline output prefixes each property and leaves IPv6 colons in the value.
    return dict(line.split(":", 1) for line in output.splitlines() if ":" in line)


def wifi_ip_configuration(properties, family):
    result = {}
    for field, name in (("ADDRESS", "addresses"), ("DNS", "dns")):
        values = [value for key, value in properties.items()
                  if key.startswith(f"{family}.{field}[") and value and value != "--"]
        if values:
            result[name] = values
    gateway = properties.get(f"{family}.GATEWAY")
    if gateway and gateway != "--":
        result["gateway"] = gateway
    return result


def active_wifi_connection():
    fields = ("GENERAL.DEVICE,GENERAL.TYPE,GENERAL.STATE,GENERAL.CON-UUID,"
              "IP4.ADDRESS,IP4.GATEWAY,IP4.DNS,IP6.ADDRESS,IP6.GATEWAY,IP6.DNS")
    try:
        devices = nmcli("-t", "-m", "multiline", "-f", fields, "device", "show", wait=2)
    except RuntimeError:
        return None
    for device in devices.split("\n\n"):
        properties = nmcli_properties(device)
        profile = properties.get("GENERAL.CON-UUID")
        interface = properties.get("GENERAL.DEVICE")
        state = properties.get("GENERAL.STATE", "").split(" ", 1)[0]
        if properties.get("GENERAL.TYPE") != "wifi" or state != "100" or not interface or not profile:
            continue
        try:
            wifi = nmcli_properties(nmcli("-t", "-m", "multiline", "-f", "802-11-wireless.ssid,802-11-wireless.mode",
                                         "connection", "show", "uuid", profile, wait=2))
        except RuntimeError:
            continue
        ssid = wifi.get("802-11-wireless.ssid")
        if ssid and wifi.get("802-11-wireless.mode", "") in ("", "infrastructure"):
            return {"ssid": ssid, "interface": interface, "ipv4": wifi_ip_configuration(properties, "IP4"),
                    "ipv6": wifi_ip_configuration(properties, "IP6")}
    return None


def usb_detected():
    return any((read(device / "idVendor"), read(device / "idProduct")) == WIFI_USB
               for device in Path("/sys/bus/usb/devices").glob("*"))


def active_connections():
    return dict(row for line in nmcli("-t", "-f", "DEVICE,UUID", "connection", "show", "--active").splitlines()
                if len(row := terse_fields(line)) == 2)


def wifi_networks(interface, rescan):
    raw = nmcli("-t", "-f", "SSID,BSSID,SIGNAL,SECURITY,IN-USE", "device", "wifi", "list",
                "ifname", interface, "--rescan", "yes" if rescan else "no", wait=12 if rescan else 5)
    networks = []
    for line in raw.splitlines():
        parts = terse_fields(line)
        if len(parts) != 5:
            continue
        ssid, bssid, signal, security, in_use = parts
        if ssid:
            networks.append({"ssid": ssid, "bssid": bssid, "signal": integer(signal),
                             "security": security, "in_use": in_use == "*"})
    return networks


def profile_path(profile):
    return PROFILES / f"digiback-{profile}.nmconnection"


def known_wifi_networks():
    networks = []
    for path in PROFILES.glob("digiback-*.nmconnection"):
        if path == profile_path(HOTSPOT_UUID):
            continue
        config = configparser.ConfigParser(interpolation=None)
        try:
            config.read_string(path.read_text())
            if config.get("wifi", "mode", fallback="") != "infrastructure":
                continue
            ssid = bytes(int(byte) for byte in config["wifi"]["ssid"].rstrip(";").split(";")).decode()
        except (OSError, ValueError, KeyError, configparser.Error):
            continue
        if ssid:
            networks.append({"ssid": ssid, "security": config.get("wifi-security", "key-mgmt", fallback="")})
    return sorted(networks, key=lambda network: network["ssid"].casefold())


def iw_info(*args):
    return subprocess.run(
        ["iw", *args, "info"], timeout=3, capture_output=True, text=True,
        errors="replace", check=True, env={**os.environ, "LC_ALL": "C"},
    ).stdout


def phy_ap_support(info):
    block = re.search(r"(?m)^[ \t]*Supported interface modes:[^\n]*\n((?:[ \t]+\*[^\n]+(?:\n|$))+)", info)
    if block:
        return bool(re.search(r"(?m)^[ \t]*\*[ \t]+AP[ \t]*$", block[1]))
    return None


def hotspot_capability(interface, live, radio_enabled):
    """AP support is a capability of the selected PHY, not its current role."""
    if live:
        return "supported"
    try:
        reported = nmcli("-g", "WIFI-PROPERTIES.AP", "device", "show", interface).strip().lower()
    except RuntimeError:
        reported = ""
    if reported == "yes":
        return "supported"
    # Some drivers publish incomplete NM capabilities in station/off mode.
    # Never borrow a different adapter's capability, or use monitor/AP-VLAN as AP.
    phy = read(NET_DEVICES / interface / "phy80211/name")
    if re.fullmatch(r"phy[0-9]+", phy):
        try:
            supported = phy_ap_support(iw_info("phy", phy))
            if supported is not None:
                return "supported" if supported else "unsupported"
        except (OSError, subprocess.SubprocessError):
            pass
    if reported == "no" and radio_enabled:
        return "unsupported"
    # Preserve unknown rather than publishing a fabricated negative capability.
    return "unknown"


def wireless_mode(status):
    return "external" if status.get("role_unverified") else "hotspot" if status.get("hotspot_active") else "station" if status.get("wifi_enabled") else "off"


def wifi_device_rows():
    rows = nmcli("-t", "-f", "DEVICE,TYPE,STATE", "device", "status").splitlines()
    return [row for line in rows if len(row := terse_fields(line)) == 3 and row[1] == "wifi"]


def external_wifi_role(devices, active):
    for device, _, state in devices:
        profile = active.get(device)
        if state == "connected (externally)" or (state == "unmanaged" and profile):
            return True
        if state != "connected" or not profile or profile == HOTSPOT_UUID:
            continue
        try:
            mode = nmcli("-g", "802-11-wireless.mode", "connection", "show", "uuid", profile).strip().lower()
        except RuntimeError:
            return True
        # NetworkManager assumes infrastructure when the mode is blank.
        if mode not in ("", "infrastructure"):
            return True
    return False


def wifi_status(rescan=False):
    serial = device_serial()
    default_name = factory_hotspot_ssid(serial)
    band = DEFAULT_HOTSPOT_CHANNEL[0]
    with contextlib.suppress(ValueError):
        band = configured_hotspot_channel(hotspot_radio_profile()[1])[0]
    result = {
        "interface": None, "radio_enabled": False, "connected_ssid": None,
        "hotspot_active": False, "hotspot_supported": False, "networks": [],
        "known_networks": known_wifi_networks(),
        "wifi_enabled": False, "hotspot_interface": None, "hotspot_address": None,
        "hotspot_band": "5" if band == "a" else "2.4", "portal_url": f"http://{SHARE_HOSTNAME}/",
        "hotspot_default_ssid": default_name, "hotspot_ssid": default_name,
        "hotspot_live_ssid": None,
        "hotspot_default_password": serial, "hotspot_password": serial,
        "hotspot_has_saved_password": profile_path(HOTSPOT_UUID).is_file(),
        "usb_detected": usb_detected(),
    }
    saved_password = None
    if result["hotspot_has_saved_password"]:
        # Credentials are used by the local settings screen, never by the download page.
        result["hotspot_password"] = None
        try:
            ssid, = terse_fields(nmcli("-t", "-g", "802-11-wireless.ssid", "connection", "show", "uuid", HOTSPOT_UUID))
            result["hotspot_live_ssid"] = ssid or None
            result["hotspot_ssid"] = default_name if not ssid or ssid in OLD_HOTSPOT_SSIDS else ssid
            saved_password = hotspot_password()
            result["hotspot_password"] = serial if saved_password == chip_id_base36() else saved_password
        except (RuntimeError, ValueError):
            pass
    def unavailable(kind, reason):
        result.update(hardware_fault=kind, status=reason, wifi_enabled=False,
                      hotspot_active=False, hotspot_supported=False)
        return result

    try:
        result["radio_enabled"] = nmcli("radio", "wifi") == "enabled"
        devices = wifi_device_rows()
        active = active_connections() if devices else {}
    except (OSError, RuntimeError):
        return unavailable("management", "无法读取无线管理服务状态，请检查 NetworkManager")
    station_intent = read(WIFI_INTENT)
    result["wifi_enabled"] = result["radio_enabled"] and station_intent != "off"
    # Prefer an available managed adapter over an unavailable secondary VIF.
    wifi = sorted((row for row in devices if row[2] not in ("unmanaged", "connected (externally)")),
                  key=lambda row: (row[2] == "unavailable", row[0] != "wlan0", row[0]))
    result["wifi_devices"] = [row[0] for row in wifi]
    if external_wifi_role(devices, active):
        result.update(role_unverified=True, wifi_enabled=False, status=EXTERNAL_WIFI_STATUS)
    if not wifi:
        if result.get("role_unverified"):
            return result
        if devices:
            return unavailable("unmanaged", "无线接口未受 NetworkManager 管理")
        if result["usb_detected"]:
            return unavailable("no_interface", "已识别无线 USB 模块，内核尚未提供可管理的无线接口")
        return unavailable("not_detected", "未检测到可用无线网卡，请检查模块连接")
    live_ap = next((row[0] for row in wifi if active.get(row[0]) == HOTSPOT_UUID), None)
    selected = live_ap or next((row[0] for row in wifi if row[0] in active), wifi[0][0])
    interface, _, state = next(row for row in wifi if row[0] == selected)
    result["interface"] = interface
    result["device_state"] = state
    if state == "unavailable" and result["radio_enabled"] and not live_ap and not result.get("role_unverified"):
        return unavailable("unavailable", "无线接口当前不可用，请检查驱动、射频开关和设备连接")
    capability = hotspot_capability(interface, live_ap is not None, result["radio_enabled"])
    result["hotspot_capability"] = capability
    result["hotspot_supported"] = capability == "supported"
    if live_ap:
        result["wifi_enabled"] = False
        result["hotspot_active"] = True
        result["hotspot_interface"] = live_ap
        result["hotspot_password"] = saved_password
        try:
            address, _ = interface_address(live_ap)
            result["hotspot_address"] = str(address)
        except (OSError, RuntimeError, ValueError, subprocess.SubprocessError):
            pass
    elif not result.get("role_unverified") and result["radio_enabled"] and state == "connected" and active.get(interface):
        # A verified station association wins over an obsolete intent file.
        result["wifi_enabled"] = True
    if result.get("role_unverified"):
        return result
    if live_ap:
        result["status"] = "个人热点已开启"
    elif not result["wifi_enabled"]:
        result["status"] = "Wi-Fi 已关闭"
    elif state == "unavailable":
        result["status"] = "无线接口当前不可用"
    else:
        if active.get(interface) and state == "connected":
            result["station_uuid"] = active[interface]
            try:
                ssid, = terse_fields(nmcli("-t", "-g", "802-11-wireless.ssid", "connection", "show", "uuid", active[interface]))
                result["connected_ssid"] = ssid or None
            except (RuntimeError, ValueError):
                pass
        try:
            result["networks"] = wifi_networks(interface, rescan)
        except RuntimeError:
            if rescan:
                raise
        result["status"] = "已连接" if result.get("station_uuid") else "未连接"
    return result


def interface_address(interface):
    info = json.loads(subprocess.check_output(
        ["ip", "-j", "-4", "address", "show", "dev", interface], text=True, timeout=4))
    for entry in info:
        for address in entry.get("addr_info", []):
            if address.get("scope") == "global":
                return ipaddress.IPv4Address(address["local"]), address["prefixlen"]
    raise RuntimeError("热点没有获得 IPv4 地址")


def validate_ssid(text):
    if not isinstance(text, str) or not 1 <= len(text.encode("utf-8")) <= 32 or not text.isprintable():
        raise ValueError("网络名称需为 1–32 个 UTF-8 字节")
    return text


def validate_password(password, mode):
    if not isinstance(password, str):
        raise ValueError("密码格式错误")
    if not mode:
        if password:
            raise ValueError("开放网络无需密码")
    elif not (re.fullmatch(r"[ -~]{8,63}", password)
              or mode == "wpa-psk" and re.fullmatch(r"[0-9a-fA-F]{64}", password)):
        raise ValueError("密码需为 8–63 个可打印 ASCII 字符")
    return password


def hotspot_radio_profile():
    saved = read(HOTSPOT_RADIO_PROFILE)
    if not saved:
        return "wpa-psk", DEFAULT_HOTSPOT_CHANNEL
    profile = json.loads(saved)
    if not isinstance(profile, dict):
        raise ValueError("热点无线配置无效")
    mode, band, channel = (profile.get(key) for key in ("security", "band", "channel"))
    if mode not in ("wpa-psk", "sae") or not valid_hotspot_channel(band, channel):
        raise ValueError("热点无线配置的认证方式或信道无效")
    return mode, (band, channel)


def valid_hotspot_channel(band, channel):
    return type(channel) is int and (
        (band == "bg" and 1 <= channel <= 13) or (band == "a" and 1 <= channel < 185)
    )


def saved_hotspot_channels():
    profile = configparser.ConfigParser(interpolation=None)
    with contextlib.suppress(configparser.Error):
        profile.read_string(read(profile_path(HOTSPOT_UUID)))
        band = profile.get("wifi", "band", fallback="")
        if band in HOTSPOT_BANDS.values():
            channel = integer(profile.get("wifi", "channel", fallback=""))
            if valid_hotspot_channel(band, channel):
                return (band, channel), (band, channel)
            # An inactive band edit can leave the last successful channel in
            # a different band. Keep it in the same NetworkManager profile.
            last_band, _, number = profile.get("user", HOTSPOT_LAST_CHANNEL_KEY, fallback="").partition(":")
            last_channel = integer(number)
            last = (last_band, last_channel) if valid_hotspot_channel(last_band, last_channel) else None
            return (band, None), last
    return None, None


def configured_hotspot_channel(default, band=None):
    configured, last = saved_hotspot_channels()
    band = band or (configured or default)[0]
    if last and last[0] == band:
        return last
    return default if default[0] == band else (band, None)


def hotspot_configuration(data):
    mode, default_channel = hotspot_radio_profile()
    band = data.get("band")
    if "band" in data and (not isinstance(band, str) or band not in HOTSPOT_BANDS):
        raise ValueError("热点频段无效")
    return mode, configured_hotspot_channel(default_channel, HOTSPOT_BANDS.get(band))


def eligible_hotspot_channels(info, band):
    # Read only entries under "Frequencies:", including their indented continuation lines.
    lines = info.expandtabs().splitlines()
    entries = {}
    section_indent = None
    entry_channel = None
    for line in lines:
        text = line.strip()
        if not text:
            continue
        indent = len(line) - len(line.lstrip())
        if text == "Frequencies:":
            section_indent = indent
            entry_channel = None
            continue
        if section_indent is None or indent <= section_indent:
            section_indent = None
            continue
        if text.startswith("*"):
            entry_channel = None
            entry = re.fullmatch(r"\*\s+(\d+) MHz\s+\[(\d+)\](.*)", text)
            if entry:
                frequency, channel = map(int, entry.group(1, 2))
                expected = (2407 if band == "bg" else 5000) + 5 * channel
                if frequency == expected and valid_hotspot_channel(band, channel):
                    entry_channel = channel
                    entries.setdefault(channel, []).append(entry[3])
        elif entry_channel is not None:
            entries[entry_channel][-1] += " " + text
    restricted = re.compile(
        r"\b(?:disabled|no[\s-]+(?:ir|20[\s-]*mhz)|passive|radar|dfs|"
        r"indoor[\s-]+only|only[\s-]+indoor)\b", re.I,
    )
    return {channel for channel, flags in entries.items()
            if not any(restricted.search(record) for record in flags)}


def hotspot_channel_label(channel):
    band, number = channel
    label = "2.4 GHz" if band == "bg" else "5 GHz"
    return f"{label} 信道 {number}" if number is not None else f"{label}（未指定信道）"


def select_hotspot_channel(interface, requested, *, exact=False):
    band, preferred = requested
    label = hotspot_channel_label(requested)
    try:
        phy = read(NET_DEVICES / interface / "phy80211/name")
        if not re.fullmatch(r"phy[0-9]+", phy):
            match = re.search(r"(?m)^[ \t]*wiphy[ \t]+([0-9]+)[ \t]*$", iw_info("dev", interface))
            if not match:
                raise RuntimeError(f"{label}：无法识别当前无线接口的 PHY")
            phy = f"phy{match[1]}"
        info = iw_info("phy", phy)
    except subprocess.TimeoutExpired:
        raise RuntimeError(f"{label}：查询无线网卡信道超时") from None
    except (OSError, subprocess.SubprocessError):
        raise RuntimeError(f"{label}：无法读取当前无线网卡的信道信息") from None
    if phy_ap_support(info) is False:
        raise RuntimeError(f"{label}：当前无线网卡不支持热点模式")
    eligible = eligible_hotspot_channels(info, band)
    if preferred in eligible:
        return requested
    if not exact:
        for channel in HOTSPOT_CHANNEL_ORDER[band]:
            if channel in eligible:
                return band, channel
        if eligible:
            return band, min(eligible)
    reason = "该信道当前不可用于热点" if exact else "当前无线网卡在该频段没有确认可用的 20 MHz 热点信道"
    raise RuntimeError(f"{label}：{reason}")


def hotspot_keyfile(status, data, mode, channel):
    ssid, password = hotspot_credentials(data, status, mode)
    return keyfile(HOTSPOT_UUID, ssid, mode, validate_password(password or hotspot_password(), mode),
                   hotspot=True, ap_channel=channel)


def keyfile(profile, ssid, mode, password, hotspot, hidden=False, ap_channel=None):
    # Use the keyfile byte-array form to preserve UTF-8 and reserve all delimiters.
    encoded = "".join(f"{byte};" for byte in ssid.encode("utf-8"))
    label = "DigiBack hotspot" if hotspot else f"DigiBack Wi-Fi {profile[:8]}"
    lines = [
        "[connection]", f"id={label}", f"uuid={profile}", "type=wifi",
        f"autoconnect={'false' if hotspot else 'true'}", "",
        "[wifi]", f"mode={'ap' if hotspot else 'infrastructure'}", f"ssid={encoded}",
    ]
    if hotspot:
        band, channel = ap_channel or DEFAULT_HOTSPOT_CHANNEL
        lines.append(f"band={band}")
        if channel is not None:
            lines.append(f"channel={channel}")
    if hidden:
        lines += ["hidden=true"]
    if mode:
        lines += ["", "[wifi-security]", f"key-mgmt={mode}"]
        if hotspot:
            lines += ["proto=rsn;", "pairwise=ccmp;", "group=ccmp;"]
            if mode == "sae":
                lines += ["pmf=3"]
        if password:
            escaped = password.replace("\\", "\\\\").replace(" ", "\\s")
            lines += [f"psk={escaped}"]
    lines += ["", "[ipv4]", f"method={'shared' if hotspot else 'auto'}", "",
              "[ipv6]", f"method={'disabled' if hotspot else 'auto'}", ""]
    return "\n".join(lines).encode("utf-8")


def write_profile(path, content):
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".digiback.", delete=False) as file:
        temporary = Path(file.name)
        try:
            file.write(content)
            file.flush()
            os.fsync(file.fileno())
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)

def configure_hotspot_dns(interface):
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,15}", interface):
        raise ValueError("热点接口名称无效")
    content = f"local=/{SHARE_HOSTNAME}/\ninterface-name={SHARE_HOSTNAME},{interface}/4"
    if read(HOTSPOT_DNS_CONF) == content:
        return False
    HOTSPOT_DNS_CONF.parent.mkdir(parents=True, exist_ok=True)
    write_profile(HOTSPOT_DNS_CONF, (content + "\n").encode("ascii"))
    return True


class HotspotDriverError(RuntimeError):
    pass


def _driver_error_for_line(interface, raw):
    # Avoid forwarding SSIDs, MACs, passwords or untrusted free-form driver text.
    # AP-DISABLED alone can be emitted during an intentional reconfiguration.
    marker = f"{interface}: "
    line = raw.strip()
    if not line.startswith(marker):
        return None
    msg = line[len(marker):].lower()
    if msg.startswith("failed to start ap functionality"):
        return "无线驱动拒绝启动热点"
    if msg.startswith("failed to set beacon"):
        return "无线驱动无法发送热点信标"
    if msg.startswith("could not generate wpa ie"):
        return "无线驱动无法生成热点加密参数"
    if msg.startswith(("frequency not allowed", "frequency is not allowed",
                       "configured channel (")) and ("not allowed" in msg or "not in" in msg):
        return "所选信道不允许启动热点"
    return None


@contextlib.contextmanager
def hotspot_driver_feedback(interface):
    """Early UI feedback while NetworkManager completes/rolls back activation.

    The journal is optional; never substitute another interface's event or an
    old failure from a previous attempt. The normal bounded nmcli/rollback path
    remains authoritative; no credentials or journal text cross the UI pipe.
    """
    import threading
    holder = []
    watcher = None
    reader = None
    # Epoch with microseconds: journalctl relative "-n0 -f" alone could miss
    # an immediate error before it has subscribed.
    start = str(time.time_ns() // 1000)
    since = "@" + start[:-6] + "." + start[-6:]
    try:
        watcher = subprocess.Popen(
            ["journalctl", "-b", "--no-pager", "-u", "wpa_supplicant.service",
             "--since", since, "--follow", "--no-tail", "-o", "cat"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
            errors="replace", env={**os.environ, "LC_ALL": "C"}, bufsize=1)
    except (OSError, ValueError):
        pass
    if watcher is not None:
        def consume():
            try:
                for raw in watcher.stdout:
                    reason = _driver_error_for_line(interface, raw)
                    if reason is not None:
                        holder.append(reason)
                        print(json.dumps({"event": "hotspot-driver-error", "error": reason},
                                         ensure_ascii=False), file=sys.stderr, flush=True)
                        break
            except (OSError, ValueError):
                pass
        reader = threading.Thread(target=consume, daemon=True)
        reader.start()
    try:
        yield holder
    finally:
        if watcher is not None:
            if watcher.poll() is None:
                watcher.terminate()
            try:
                watcher.wait(timeout=1)
            except subprocess.TimeoutExpired:
                watcher.kill()
                watcher.wait()
            if reader is not None:
                reader.join(timeout=1)
            watcher.stdout.close()


def activate_profile(profile, interface, content=None, bssid=""):
    path = profile_path(profile)
    previous = path.read_bytes() if content is not None and path.is_file() else None
    old_active = active_connections().get(interface)
    if content is not None:
        write_profile(path, content)
    try:
        if content is not None:
            nmcli("connection", "load", str(path))
        feedback = hotspot_driver_feedback(interface) if profile == HOTSPOT_UUID else contextlib.nullcontext([])
        with feedback as driver_errors:
            try:
                nmcli("connection", "up", "uuid", profile, "ifname", interface,
                      *(["ap", bssid] if bssid else []), wait=25)
            except (OSError, RuntimeError):
                if driver_errors:
                    raise HotspotDriverError(driver_errors[0]) from None
                raise
    except (OSError, RuntimeError) as activation_error:
        try:
            if content is not None and previous is None:
                path.unlink(missing_ok=True)
                nmcli("connection", "reload")
            elif previous is not None:
                write_profile(path, previous)
                nmcli("connection", "load", str(path))
            # The hotspot transaction restores an old AP only after rechecking its channel.
            if old_active and (old_active != HOTSPOT_UUID or profile != HOTSPOT_UUID):
                if active_connections().get(interface) != old_active:
                    if old_active == HOTSPOT_UUID:
                        restore_hotspot(interface)
                    else:
                        nmcli("connection", "up", "uuid", old_active, "ifname", interface, wait=12)
        except (OSError, RuntimeError):
            raise RuntimeError(f"{activation_error}；恢复原无线连接失败") from None
        raise


class WifiCredentialsError(RuntimeError):
    pass


def connect_station(profile, interface, content=None, bssid="", secure=False):
    try:
        activate_profile(profile, interface, content, bssid)
    except RuntimeError as error:
        detail = str(error)
        if secure and re.search(r"secrets were required|no secrets|wrong password|invalid password|incorrect password|authentication.*failed", detail, re.I):
            raise WifiCredentialsError("Wi-Fi 密码验证失败，请重新输入密码。") from None
        raise


def wifi_connect(status, data):
    ssid = validate_ssid(data.get("ssid"))
    bssid = data.get("bssid") or ""
    if not isinstance(bssid, str) or (bssid and not re.fullmatch(r"(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}", bssid)):
        raise ValueError("无效的接入点地址")
    interface = status["interface"]
    profile = str(uuid.uuid5(uuid.NAMESPACE_URL, "digiback-wifi:" + ssid))
    password = data.get("password", "")
    saved_security = next((network["security"] for network in status.get("known_networks", [])
                           if network["ssid"] == ssid), "")
    if not password and profile_path(profile).exists():
        connect_station(profile, interface, bssid=bssid, secure=saved_security in ("wpa-psk", "sae"))
        return
    access_point = next((ap for ap in status["networks"] if ap["ssid"] == ssid
                         and (not bssid or ap["bssid"].lower() == bssid.lower())), None)
    security = access_point["security"].upper() if access_point else ""
    if "802.1X" in security or "WEP" in security:
        raise ValueError("当前支持开放网络及 WPA2/WPA3 个人网络")
    if ("WPA3" in security and "WPA2" not in security) or (access_point is None and saved_security == "sae"):
        mode = "sae"
    elif "WPA" in security or password:
        mode = "wpa-psk"
    elif "OWE" in security:
        mode = "owe"
    else:
        mode = ""
    if mode != "owe":
        validate_password(password, mode)
    elif password:
        raise ValueError("开放网络无需密码")
    content = keyfile(profile, ssid, mode, password, hotspot=False, hidden=access_point is None)
    connect_station(profile, interface, content, bssid, secure=mode in ("wpa-psk", "sae"))



def hotspot_credentials(data, status, mode="wpa-psk"):
    ssid = validate_ssid(data.get("ssid") or status["hotspot_ssid"])
    if password := data.get("password"):
        return ssid, validate_password(password, mode)
    chip_id = chip_id_base36()
    if status["hotspot_has_saved_password"]:
        # Only the old factory default migrates when the user leaves the field blank.
        saved = read(profile_path(HOTSPOT_UUID))
        old_default = chip_id and re.search(r"(?m)^psk=" + re.escape(chip_id) + r"$", saved)
        if not old_default:
            return ssid, None
    serial = device_serial()
    if not serial:
        raise RuntimeError("无法读取芯片序列号，请填写热点密码")
    return ssid, validate_password(serial, mode)


def hotspot_password():
    # Called locally for the physical share dialog only.
    try:
        saved = nmcli("--show-secrets", "-g", "802-11-wireless-security.psk", "connection", "show", "uuid", HOTSPOT_UUID)
    except (OSError, RuntimeError):
        raise RuntimeError("无法读取已保存的热点密码，请重新输入") from None
    return validate_password(saved, "wpa-psk")


def radio_on():
    if nmcli("radio", "wifi") != "enabled":
        nmcli("radio", "wifi", "on")


def publish_hotspot(status):
    if interface := status.get("hotspot_interface"):
        write_profile(HOTSPOT_INTERFACE, interface.encode("ascii"))
    else:
        HOTSPOT_INTERFACE.unlink(missing_ok=True)
    return status


def wait_for_device(interface, limit=8):
    deadline = time.monotonic() + limit
    while time.monotonic() < deadline:
        with contextlib.suppress(RuntimeError):
            state = integer(nmcli("-g", "GENERAL.STATE", "device", "show", interface, wait=2).split(" ")[0])
            if state is not None and 30 <= state <= 100:
                return
        time.sleep(.35)
    raise RuntimeError("无线接口尚未准备好，请稍后重试")


def pause_wifi_for_hotspot(status):
    for device in status["wifi_devices"]:
        nmcli("device", "set", device, "autoconnect", "no")
    connections = active_connections()
    stations = [device for device in status["wifi_devices"]
                if connections.get(device) and connections[device] != HOTSPOT_UUID]
    for device in stations:
        nmcli("device", "disconnect", device)
    if stations:
        # Allow the USB radio to finish leaving station mode before starting AP.
        time.sleep(2)


def restore_hotspot(interface):
    # Rollback restores the original profile as-is, so require its exact channel.
    channel, _ = saved_hotspot_channels()
    if channel is None or channel[1] is None:
        raise RuntimeError("无法确认原热点信道")
    select_hotspot_channel(interface, channel, exact=True)
    try:
        nmcli("connection", "load", str(profile_path(HOTSPOT_UUID)))
        nmcli("connection", "up", "uuid", HOTSPOT_UUID, "ifname", interface, wait=14)
    except (OSError, RuntimeError):
        raise RuntimeError(f"{hotspot_channel_label(channel)}：恢复原热点失败") from None


def hotspot_start(status, data):
    if status.get("hotspot_active"):
        if data:
            raise RuntimeError(HOTSPOT_SETTINGS_LOCKED)
        # The web service may restart while AP is already running. Recover its
        # binding marker if necessary, without touching the radio or channel.
        if status.get("hotspot_interface") and read(HOTSPOT_INTERFACE) != status["hotspot_interface"]:
            return publish_hotspot(status)
        return status
    interface = status["interface"]
    if not interface or (not status["hotspot_supported"] and status.get("hotspot_capability") != "unknown"):
        raise RuntimeError("当前无线网卡未提供热点模式")
    mode, requested = hotspot_configuration(data)
    channel = select_hotspot_channel(interface, requested)
    label = hotspot_channel_label(channel)
    content = hotspot_keyfile(status, data, mode, channel)
    devices = list(status["wifi_devices"])
    autoconnect = {}
    try:
        before = active_connections()
        for device in devices:
            # Do not start a disruptive operation without knowing how to undo it.
            value = nmcli("-g", "GENERAL.AUTOCONNECT", "device", "show", device).strip().lower()
            if value not in ("yes", "no"):
                raise RuntimeError
            autoconnect[device] = value
    except (OSError, RuntimeError):
        raise RuntimeError(f"{label}：无法读取原无线连接或自动连接设置；原连接未更改") from None
    def snapshot(path):
        try:
            return path.read_bytes()
        except FileNotFoundError:
            return None
    ap_path = profile_path(HOTSPOT_UUID)
    old_files = {path: snapshot(path) for path in (WIFI_INTENT, HOTSPOT_DNS_CONF, ap_path)}
    activation_attempted = False
    try:
        try:
            pause_wifi_for_hotspot(status)
            radio_on()
            wait_for_device(interface)
        except (OSError, RuntimeError):
            raise RuntimeError(f"{label}：无线网卡未能准备好启动热点") from None
        configure_hotspot_dns(interface)
        # Eligibility can change as the radio comes up or leaves station mode.
        # Recheck the original preference, even if preflight needed a fallback.
        final_channel = select_hotspot_channel(interface, requested)
        if final_channel != channel:
            label = hotspot_channel_label(final_channel)
            content = hotspot_keyfile(status, data, mode, final_channel)
        activation_attempted = True
        try:
            activate_profile(HOTSPOT_UUID, interface, content)
        except (OSError, RuntimeError) as error:
            detail = str(error).lower()
            if isinstance(error, HotspotDriverError):
                reason = str(error)
            elif re.search(r"超时|timed out|timeout|time-out", detail):
                reason = "启动热点超时"
            elif re.search(r"\b(?:channel|frequency|frequencies|regulatory)\b", detail):
                reason = "无线驱动拒绝使用该信道启动热点"
            else:
                reason = "无线驱动或 NetworkManager 无法启动热点"
            raise RuntimeError(f"{label}：{reason}") from None
        write_profile(WIFI_INTENT, b"off")
        try:
            actual = wifi_status()
        except (OSError, RuntimeError):
            raise RuntimeError(f"{label}：无法确认热点是否已启动") from None
        if actual.get("hotspot_interface") != interface or not actual.get("hotspot_active") or actual.get("wifi_enabled"):
            raise RuntimeError(f"{label}：未检测到已启动的个人热点")
        return publish_hotspot(actual)
    except (OSError, RuntimeError, ValueError) as error:
        rollback_failed = False
        def restore(fn, *args, **kwargs):
            nonlocal rollback_failed
            try:
                return fn(*args, **kwargs)
            except (OSError, RuntimeError, ValueError):
                rollback_failed = True
        now = restore(active_connections)
        now = now if isinstance(now, dict) else {}
        if now.get(interface) == HOTSPOT_UUID and before.get(interface) != HOTSPOT_UUID:
            restore(nmcli, "connection", "down", "uuid", HOTSPOT_UUID)
        for path, previous in old_files.items():
            try:
                if snapshot(path) == previous:
                    continue
                if previous is None:
                    path.unlink(missing_ok=True)
                else:
                    write_profile(path, previous)
                if path == ap_path:
                    if previous is None:
                        nmcli("connection", "reload")
                    else:
                        nmcli("connection", "load", str(path))
            except (OSError, RuntimeError, ValueError):
                rollback_failed = True
        if not status["radio_enabled"]:
            restore(nmcli, "radio", "wifi", "off")
        else:
            for device in devices:
                old = before.get(device)
                if old == HOTSPOT_UUID:
                    if now.get(device) != old or activation_attempted:
                        restore(restore_hotspot, device)
                elif old and now.get(device) != old:
                    restore(nmcli, "connection", "up", "uuid", old, "ifname", device, wait=14)
        for device, value in autoconnect.items():
            restore(nmcli, "device", "set", device, "autoconnect", value)
        if rollback_failed:
            raise RuntimeError(f"{error}；恢复原无线状态未完成，请检查无线设置") from None
        raise


def wifi_enable(status):
    interface = status["interface"]
    live = status["hotspot_active"]
    if live:
        nmcli("connection", "down", "uuid", HOTSPOT_UUID)
    try:
        radio_on()
        wait_for_device(interface)
        nmcli("device", "set", interface, "autoconnect", "yes")
        write_profile(WIFI_INTENT, b"on")
    except (OSError, RuntimeError, ValueError) as error:
        try:
            if live:
                nmcli("device", "set", interface, "autoconnect", "no")
                restore_hotspot(interface)
            elif not status["radio_enabled"]:
                nmcli("radio", "wifi", "off")
        except (OSError, RuntimeError):
            raise RuntimeError(f"{error}；恢复原无线模式失败") from None
        raise


def wifi_action(action, data):
    with WIFI_LOCK.open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError("无线设置正在应用") from None
        if action == "wifi-off-all":
            devices = wifi_device_rows()
            if devices and external_wifi_role(devices, active_connections()):
                raise RuntimeError(EXTERNAL_WIFI_STATUS)
            nmcli("radio", "wifi", "off")
            write_profile(WIFI_INTENT, b"off")
            return publish_hotspot(wifi_status())
        status = wifi_status()
        # Compare under the same exclusive lock used to change modes. A stale
        # UI request must never tear down a different, unconfirmed role.
        if status.get("hardware_fault"):
            raise RuntimeError(status["status"])
        if "_expected_mode" in data:
            data = dict(data)
            if data.pop("_expected_mode") != wireless_mode(status):
                raise RuntimeError("无线模式已改变，请确认当前状态后重试")
        if status.get("role_unverified"):
            raise RuntimeError(status["status"])
        if action == "wifi-scan":
            if not status["wifi_enabled"]:
                raise RuntimeError("请先开启 Wi-Fi")
            return wifi_status(rescan=True)
        if action == "hotspot-start":
            return hotspot_start(status, data)
        if action == "hotspot-save":
            if status["hotspot_active"]:
                raise RuntimeError(HOTSPOT_SETTINGS_LOCKED)
            path = profile_path(HOTSPOT_UUID)
            old = path.read_bytes() if path.exists() else None
            mode, (band, _) = hotspot_configuration(data)
            _, last = saved_hotspot_channels()
            channel = last if last and last[0] == band else (band, None)
            content = hotspot_keyfile(status, data, mode, channel)
            if last and last[0] != band:
                content += f"\n[user]\n{HOTSPOT_LAST_CHANNEL_KEY}={last[0]}:{last[1]}\n".encode("ascii")
            write_profile(path, content)
            try:
                nmcli("connection", "load", str(path))
            except (OSError, RuntimeError):
                if old is None:
                    path.unlink(missing_ok=True)
                else:
                    write_profile(path, old)
                raise RuntimeError(f"{hotspot_channel_label(channel)}：无法保存热点配置") from None
            return wifi_status()
        if action == "hotspot-stop":
            if not status["hotspot_active"]:
                return status
            # Close just the AP profile. Cycling the entire USB radio here can
            # wedge its firmware and prevents a subsequent AP session.
            for device in status["wifi_devices"]:
                nmcli("device", "set", device, "autoconnect", "no")
            write_profile(WIFI_INTENT, b"off")
            nmcli("connection", "down", "uuid", HOTSPOT_UUID)
            actual = wifi_status()
            if actual.get("role_unverified") or actual["hotspot_active"] or actual["wifi_enabled"]:
                raise RuntimeError("未能确认热点已关闭")
            return publish_hotspot(actual)
        if not status["interface"]:
            raise RuntimeError(status["status"])
        if action == "wifi-radio":
            enabled = data.get("enabled")
            if type(enabled) is not bool:
                raise ValueError("无线开关值无效")
            if enabled:
                wifi_enable(status)
            elif not status["hotspot_active"]:
                nmcli("radio", "wifi", "off")
                write_profile(WIFI_INTENT, b"off")
        elif action == "wifi-connect":
            if not status["wifi_enabled"]:
                raise RuntimeError("请先开启 Wi-Fi")
            wifi_connect(status, data)
        else:
            raise ValueError("无线操作无效")
        return publish_hotspot(wifi_status())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("identity", "telemetry", "set-time", "auto-time-status", "auto-time-set", "wifi-status", "wifi-scan",
                                          "wifi-connect", "wifi-radio", "wifi-off-all", "hotspot-start", "hotspot-stop", "hotspot-save"))
    action = parser.parse_args().action
    try:
        if action == "identity":
            result = identity()
        elif action == "telemetry":
            result = telemetry()
        elif action == "auto-time-status":
            result = auto_time()
        elif action == "wifi-status":
            result = wifi_status()
        else:
            raw = sys.stdin.read(8193)
            if len(raw) > 8192:
                raise ValueError("设置请求过大")
            data = json.loads(raw) if raw.strip() else {}
            if not isinstance(data, dict):
                raise ValueError("设置请求格式错误")
            result = set_system_clock(data) if action == "set-time" else auto_time(data) if action == "auto-time-set" else wifi_action(action, data)
        print(json.dumps(result, ensure_ascii=False))
        return 0
    except WifiCredentialsError as error:
        print(json.dumps({"error": str(error), "error_code": "wifi-password"}, ensure_ascii=False))
        return 1
    except (OSError, ValueError, RuntimeError) as error:
        print(json.dumps({"error": str(error)}, ensure_ascii=False))
        return 1


if __name__ == "__main__":
    sys.exit(main())
