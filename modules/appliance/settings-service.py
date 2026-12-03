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
HOTSPOT_BANDS = {"2.4": ("bg", 6), "5": ("a", 44)}
HOTSPOT_RADIO_PROFILE = Path("/etc/phaseone/hotspot-radio.json")
NET_DEVICES = Path("/sys/class/net")
WIFI_LOCK = Path("/run/phaseone-wifi-settings.lock")
WIFI_INTENT = Path("/run/phaseone-wifi-station")
HOTSPOT_INTERFACE = Path("/run/phaseone-hotspot-interface")
HOTSPOT_DNS_CONF = Path("/etc/NetworkManager/dnsmasq-shared.d/digiback-share.conf")
PROFILES = Path("/etc/NetworkManager/system-connections")
RELEASE_MANIFEST = Path("/userdata/phaseone/app/current/manifest.json")


def read(path):
    try:
        return Path(path).read_text(errors="replace").strip("\0 \t\n")
    except OSError:
        return ""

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
    for iface in sorted(Path("/sys/class/net").iterdir() if Path("/sys/class/net").is_dir() else []):
        if not (iface / "phy80211").exists():
            continue
        device = (iface / "device").resolve()
        if (read(device.parent / "idVendor"), read(device.parent / "idProduct")) != WIFI_USB:
            continue
        mac = read(iface / "address")
        if read(iface / "addr_assign_type") != "0" or not re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", mac):
            continue
        return {"model": "Realtek RTL8812CU", "mac_address": mac.upper(), "usb_id": ":".join(WIFI_USB)}
    if usb_detected():
        return {"model": "Realtek RTL8812CU", "usb_id": ":".join(WIFI_USB)}
    return {}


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


def emmc_capacity():
    for device in sorted(Path("/sys/class/block").glob("mmcblk*")):
        if not re.fullmatch(r"mmcblk\d+", device.name) or read(device / "device/type") != "MMC":
            continue
        sectors = integer(read(device / "size"))
        if sectors:
            return sectors * 512
    return None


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
    wireless = wireless_identity()
    connection = active_wifi_connection()
    if connection is not None:
        wireless["connection"] = connection
    return {
        "serial_number": serial,
        "chip_id_source": "rockchip-otp" if serial else None,
        "wireless": wireless,
        "cpu": cpu,
        "cpu_cores": os.cpu_count(),
        "memory_total_bytes": memory()["memory_total_bytes"],
        "storage_total_bytes": emmc_capacity(),
        "os_version": os_release.get("PRETTY_NAME") or platform.system(),
        "app_version": release,
        "kernel_version": platform.release(),
        "board_model": read("/sys/firmware/devicetree/base/model") or None,
        "hotspot_default_ssid": factory_hotspot_ssid(serial),
    }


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
    result["radio_enabled"] = nmcli("radio", "wifi") == "enabled"
    station_intent = read(WIFI_INTENT)
    result["wifi_enabled"] = result["radio_enabled"] and station_intent != "off"
    devices = [terse_fields(line) for line in nmcli("-t", "-f", "DEVICE,TYPE,STATE", "device", "status").splitlines()]
    wifi = sorted((row for row in devices if len(row) == 3 and row[1] == "wifi"),
                  key=lambda row: (row[0] != "wlan0", row[0]))
    result["wifi_devices"] = [row[0] for row in wifi]
    if not wifi:
        result["status"] = ("已识别 RTL8812CU USB 设备，内核尚未提供无线接口"
                            if result["usb_detected"] else "未检测到无线网卡")
        return result
    active = active_connections()
    live_ap = next((row[0] for row in wifi if active.get(row[0]) == HOTSPOT_UUID), None)
    selected = live_ap or next((row[0] for row in wifi if row[0] in active), wifi[0][0])
    interface, _, state = next(row for row in wifi if row[0] == selected)
    result["interface"] = interface
    result["device_state"] = state
    result["hotspot_supported"] = nmcli("-g", "WIFI-PROPERTIES.AP", "device", "show", interface) == "yes"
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
    if live_ap:
        result["status"] = "个人热点已开启"
    elif not result["wifi_enabled"]:
        result["status"] = "Wi-Fi 已关闭"
    elif state in ("unavailable", "unmanaged"):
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
    if (mode not in ("wpa-psk", "sae") or type(channel) is not int or
            not ((band == "bg" and 1 <= channel <= 13) or
                 (band == "a" and channel in (36, 40, 44, 48, 149, 153, 157, 161, 165)))):
        raise ValueError("热点无线配置的认证方式或信道无效")
    return mode, (band, channel)


def configured_hotspot_channel(default):
    profile = configparser.ConfigParser(interpolation=None)
    with contextlib.suppress(configparser.Error):
        profile.read_string(read(profile_path(HOTSPOT_UUID)))
        band = profile.get("wifi", "band", fallback="")
        for channel in HOTSPOT_BANDS.values():
            if channel[0] == band:
                return default if default[0] == band else channel
    return default


def hotspot_keyfile(status, data):
    mode, default_channel = hotspot_radio_profile()
    band = data.get("band")
    if "band" in data and (not isinstance(band, str) or band not in HOTSPOT_BANDS):
        raise ValueError("热点频段无效")
    channel = HOTSPOT_BANDS[band] if band else configured_hotspot_channel(default_channel)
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
        lines += [f"band={band}", f"channel={channel}"]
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


def activate_profile(profile, interface, content=None, bssid=""):
    path = profile_path(profile)
    previous = path.read_bytes() if content is not None and path.is_file() else None
    old_active = active_connections().get(interface)
    if content is not None:
        write_profile(path, content)
    try:
        if content is not None:
            nmcli("connection", "load", str(path))
        nmcli("connection", "up", "uuid", profile, "ifname", interface,
              *(["ap", bssid] if bssid else []), wait=25)
    except (OSError, RuntimeError) as activation_error:
        try:
            if content is not None and previous is None:
                path.unlink(missing_ok=True)
                nmcli("connection", "reload")
            elif previous is not None:
                write_profile(path, previous)
                nmcli("connection", "load", str(path))
            if old_active and active_connections().get(interface) != old_active:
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
    saved = nmcli("--show-secrets","-g","802-11-wireless-security.psk","connection","show","uuid",HOTSPOT_UUID)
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


def hotspot_start(status, data):
    interface = status["interface"]
    if not interface or not status["hotspot_supported"]:
        raise RuntimeError("当前无线网卡未提供热点模式")
    active = status["hotspot_active"]
    content = None if active and not data else hotspot_keyfile(status, data)
    station = active_connections().get(interface) if status["wifi_enabled"] else None
    try:
        pause_wifi_for_hotspot(status)
        radio_on()
        wait_for_device(interface)
        dns_changed = configure_hotspot_dns(interface)
        if content is not None or dns_changed:
            activate_profile(HOTSPOT_UUID, interface, content)
        write_profile(WIFI_INTENT, b"off")
    except (OSError, RuntimeError, ValueError) as error:
        try:
            if not status["radio_enabled"]:
                nmcli("radio", "wifi", "off")
            elif status["wifi_enabled"]:
                if station and active_connections().get(interface) != station:
                    nmcli("connection", "up", "uuid", station, "ifname", interface, wait=14)
                nmcli("device", "set", interface, "autoconnect", "yes")
        except (OSError, RuntimeError) as rollback:
            raise RuntimeError(f"{error}；恢复 Wi-Fi 失败：{rollback}") from None
        raise
    return publish_hotspot(wifi_status())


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
                activate_profile(HOTSPOT_UUID, interface)
            elif not status["radio_enabled"]:
                nmcli("radio", "wifi", "off")
        except (OSError, RuntimeError) as rollback:
            raise RuntimeError(f"{error}；恢复原无线模式失败：{rollback}") from None
        raise


def wifi_action(action, data):
    with WIFI_LOCK.open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError("无线设置正在应用") from None
        if action == "wifi-off-all":
            nmcli("radio", "wifi", "off")
            write_profile(WIFI_INTENT, b"off")
            return publish_hotspot(wifi_status())
        status = wifi_status()
        if action == "wifi-scan":
            if not status["wifi_enabled"]:
                raise RuntimeError("请先开启 Wi-Fi")
            return wifi_status(rescan=True)
        if action == "hotspot-start":
            return hotspot_start(status, data)
        if action == "hotspot-save":
            if status["hotspot_active"]:
                return hotspot_start(status, data)
            path = profile_path(HOTSPOT_UUID)
            old = path.read_bytes() if path.exists() else None
            write_profile(path, hotspot_keyfile(status, data))
            try:
                nmcli("connection", "load", str(path))
            except (OSError, RuntimeError):
                if old is None:
                    path.unlink(missing_ok=True)
                else:
                    write_profile(path, old)
                raise
            return wifi_status()
        if action == "hotspot-stop":
            if status["hotspot_active"]:
                nmcli("radio", "wifi", "off")
                write_profile(WIFI_INTENT, b"off")
            return publish_hotspot(wifi_status())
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
    parser.add_argument("action", choices=("identity", "telemetry", "set-time", "wifi-status", "wifi-scan",
                                          "wifi-connect", "wifi-radio", "wifi-off-all", "hotspot-start", "hotspot-stop", "hotspot-save"))
    action = parser.parse_args().action
    try:
        if action == "identity":
            result = identity()
        elif action == "telemetry":
            result = telemetry()
        elif action == "wifi-status":
            result = wifi_status()
        else:
            raw = sys.stdin.read(8193)
            if len(raw) > 8192:
                raise ValueError("设置请求过大")
            data = json.loads(raw) if raw.strip() else {}
            if not isinstance(data, dict):
                raise ValueError("设置请求格式错误")
            result = set_system_clock(data) if action == "set-time" else wifi_action(action, data)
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
