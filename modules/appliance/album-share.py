#!/usr/bin/env python3
"""File transfers selected on the device. Requests are passed on stdin."""
import sys


def remote_list_main():
    """Read local configuration only, without loading the appliance stack."""
    import json
    from pathlib import Path
    import remote_storage

    try:
        raw = sys.stdin.read(768 * 1024 + 1)
        if len(raw) > 768 * 1024:
            raise ValueError("远程存储列表请求过大")
        json.loads(raw or "{}")
        # Same persistent profile location as photo_storage.BASE/storage.
        profile = Path("/userdata/phaseone/storage/ftp-servers.json")
        result = remote_storage.Profiles(profile, None).summary()
        print(json.dumps(result, ensure_ascii=False), flush=True)
        return 0
    except (OSError, ValueError, TypeError, KeyError):
        print(json.dumps({"error":"无法读取本机的远程存储配置"}, ensure_ascii=False), flush=True)
        return 1


if __name__=="__main__" and sys.argv[1:2]==["remote-list"]:
    sys.dont_write_bytecode=True
    sys.exit(remote_list_main())


import contextlib
import ctypes
import fcntl
import ftplib
import hashlib
import html
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import ssl
import stat
import string
import subprocess
import tempfile
import time
import uuid
import urllib.request
import zipfile

# Releases are verified against their exact file manifests.
sys.dont_write_bytecode = True
from photo_storage import BASE, MOUNT, SD, open_volume, writers_running
from package_h25_iiq import publish_without_replacement

NETWORK_PATH = Path(__file__).with_name("settings-service.py")
SPEC = importlib.util.spec_from_file_location("album_network", NETWORK_PATH)
network = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(network)
FTP_PROFILES = BASE / "storage/ftp-servers.json"
SD_LOCK = Path("/run/phaseone-storage.lock")
SHARE_SESSIONS = Path("/run/phaseone-web-shares")


def respond(data):
    print(json.dumps(data, ensure_ascii=False), flush=True)


def ftp_profiles():
    try:
        return json.loads(FTP_PROFILES.read_text())
    except FileNotFoundError:
        return []


def ftp_summary(items):
    return [{key: row[key] for key in ("id", "name", "host", "port", "tls")} for row in items]


def save_ftp(data):
    server = {}
    for field, default in (("name", ""), ("host", ""), ("user", "anonymous"),
                           ("password", ""), ("directory", "/")):
        value = data.get(field, default)
        if not isinstance(value, str) or len(value) > 256 or any(ord(c) < 32 for c in value):
            raise ValueError("FTP 服务器设置无效")
        server[field] = value
    server["host"] = server["host"].strip()
    if not server["name"].strip() or not re.fullmatch(r"[a-zA-Z0-9.:%_-]{1,253}", server["host"]):
        raise ValueError("请输入服务器名称和主机地址")
    server["port"] = int(data.get("port") or 21)
    if not 1 <= server["port"] <= 65535:
        raise ValueError("FTP 端口范围为 1–65535")
    server["tls"] = data.get("tls") is True
    FTP_PROFILES.parent.mkdir(parents=True, exist_ok=True)
    with (FTP_PROFILES.parent / ".ftp-lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        items = ftp_profiles()
        index = next((i for i, saved in enumerate(items) if saved["name"] == server["name"]), len(items))
        server["id"] = items[index]["id"] if index < len(items) else uuid.uuid4().hex
        if index == len(items) and len(items) >= 32:
            raise ValueError("最多保存 32 个 FTP 服务器")
        items[index:index + 1] = [server]
        network.write_profile(FTP_PROFILES, json.dumps(items, ensure_ascii=False).encode())
    return {"servers": ftp_summary(items)}


def file_identity(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns


def selected_files(data, medium, device_number, include_raw, *, names_only=False):
    mount = MOUNT if medium == "internal" else SD
    allowed = (mount / "photo", mount / "photos")
    entries = data.get("selected")
    if not isinstance(entries, list) or not 1 <= len(entries) <= 2000:
        raise ValueError("请先选择照片，每次最多处理 2000 张")
    paths = {}
    for entry in entries:
        if not isinstance(entry, dict):
            raise ValueError("照片选择无效")
        choices = [(entry.get("jpeg"), {".jpg", ".jpeg"}, False)]
        if include_raw:
            choices.append((entry.get("raw"), {".iiq"}, False))
        elif not entry.get("jpeg"):
            choices.append((entry.get("raw"), {".iiq"}, True))
        for value, suffixes, preview in choices:
            if not value:
                continue
            path = Path(value)
            if (path.suffix.lower() not in suffixes or not any(root in path.parents for root in allowed)
                or path.resolve(strict=True) != path):
                raise ValueError("照片路径已变化，请返回相册重新选择")
            info = path.stat()
            if info.st_dev != device_number or not stat.S_ISREG(info.st_mode):
                raise ValueError("照片所在存储已更换")
            identity = file_identity(info)
            length = raw_preview(path,identity).getbuffer().nbytes if preview and not names_only else info.st_size
            paths.setdefault(path, (identity,length,preview))
    if not paths:
        raise ValueError("所选照片没有可用的文件")
    return paths


@contextlib.contextmanager
def open_selected(path, expected):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    with os.fdopen(fd, "rb") as stream:
        if file_identity(os.fstat(stream.fileno())) != expected:
            raise RuntimeError("照片已变更或存储已更换，请重新选择")
        yield stream


def file_names(paths):
    taken = set()
    for path in paths:
        name = path.name
        index = 2
        while name.casefold() in taken:
            name = f"{path.stem}-{index}{path.suffix}"
            index += 1
        taken.add(name.casefold())
        yield path, name


def raw_preview(path, expected):
    # Use the TIFF thumbnail only. Pillow leaves the sensor payload untouched.
    from PIL import Image
    buffer = io.BytesIO()
    with open_selected(path, expected) as source, Image.open(source) as image:
        if image.width>2048 or image.height>2048:
            raise RuntimeError("这张 IIQ 没有可读取的内嵌预览")
        image.convert("RGB").save(buffer, "JPEG", quality=91)
    buffer.seek(0)
    return buffer


def transfer_entries(paths):
    suffix=(path.with_suffix(".jpg") if description[2] else path for path,description in paths.items())
    return [(original,name) for original,(_,name) in zip(paths,file_names(suffix))]



def send_ftp(data, paths):
    status = network.wifi_status()
    if (not status.get("interface") or not status.get("connected_ssid")):
        raise RuntimeError("请先在设置中连接 Wi-Fi，再发送到 FTP")
    address, _ = network.interface_address(status["interface"])
    row = next((item for item in ftp_profiles() if item["id"] == data.get("server")), None)
    if not row:
        raise ValueError("所选 FTP 服务器已删除，请重新选择")
    client = ftplib.FTP_TLS(context=ssl.create_default_context()) if row["tls"] else ftplib.FTP()
    with client:
        client.connect(row["host"], row["port"], timeout=20, source_address=(str(address), 0))
        client.login(row["user"], row["password"])
        if row["tls"]:
            client.prot_p()
        client.cwd(row["directory"])
        for path, filename in transfer_entries(paths):
            partial = ".digiback-" + uuid.uuid4().hex + ".part"
            try:
                expected, _, preview = paths[path]
                with (raw_preview(path,expected) if preview else open_selected(path,expected)) as input_file:
                    client.storbinary("STOR " + partial, input_file, blocksize=256 * 1024)
                if filename in client.nlst():
                    raise RuntimeError(f"服务器已有同名照片：{filename}")
                client.rename(partial, filename)
            except Exception:
                with contextlib.suppress(ftplib.all_errors):
                    client.delete(partial)
                raise
    return {"files": len(paths)}


def move_files(paths, source_medium, source_device):
    other = "sd" if source_medium == "internal" else "internal"
    source_mount = MOUNT if source_medium == "internal" else SD
    with SD_LOCK.open("a") as lock, open_volume(other, writable=True) as (destination, fd):
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if writers_running():
            raise RuntimeError("请暂停拍摄并等照片保存结束后再移动")
        if source_device == os.fstat(fd).st_dev or source_mount.stat().st_dev != source_device:
            raise RuntimeError("源存储或目标存储已变化")
        target_root = destination / "photo"
        if target_root.is_symlink() or not target_root.is_dir():
            raise RuntimeError("另一处照片卷未就绪")
        if shutil.disk_usage(target_root).free < sum(section[1] for section in paths.values()):
            raise RuntimeError("目标存储空间不足，无法移动")
        pairs = []
        reserved = set()
        for path in paths:
            relative = path.relative_to(source_mount)
            folder = target_root.joinpath(*relative.parts[1:-1]) if relative.parts[0] == "photo" else target_root
            stem = path.stem
            if relative.parts[0] == "photos" and stem in ("capture", "developed", "preview"):
                raw = [s for s in path.parent.iterdir() if s.suffix.lower() == ".iiq" and s.stem != "capture"]
                stem = raw[0].stem if len(raw) == 1 else f"{path.parent.parent.name}-{path.parent.name}"
            target = folder / (stem + path.suffix)
            key = str(target).casefold()
            if key in reserved or os.path.lexists(target):
                raise RuntimeError(f"目标已有同名照片：{target.name}")
            reserved.add(key)
            pairs.append((path, target))
        staged = []
        published = []
        try:
            for source, target in pairs:
                if target.resolve() != target:
                    raise RuntimeError("目标照片目录已变化")
                target.parent.mkdir(parents=True, exist_ok=True)
                if target.parent.stat().st_dev != os.fstat(fd).st_dev:
                    raise RuntimeError("目标照片目录已变化")
                with tempfile.NamedTemporaryFile(dir=target.parent, prefix=".moving-", delete=False) as output:
                    temporary = Path(output.name)
                    staged.append((temporary, target))
                    with open_selected(source,paths[source][0]) as inp:
                        shutil.copyfileobj(inp, output, 1024 * 1024)
                        original = os.fstat(inp.fileno())
                    output.flush()
                    os.utime(output.fileno(), ns=(original.st_atime_ns, original.st_mtime_ns))
                    os.fsync(output.fileno())
            for temporary, target in staged:
                try:
                    publish_without_replacement(temporary, target)
                except OSError as error:
                    if error.errno not in (1, 22, 38, 95) or os.path.lexists(target):
                        raise
                    os.rename(temporary, target)
                published.append(target)
            subprocess.run(["sync", "-f", str(target_root)], check=True, timeout=30)
        except Exception:
            for target in published:
                target.unlink(missing_ok=True)
            raise
        finally:
            for temporary, _ in staged:
                temporary.unlink(missing_ok=True)
        if source_mount.stat().st_dev != source_device:
            raise RuntimeError("目标已保存，源存储已拔出，源文件保留")
        if any(file_identity(source.stat())!=paths[source][0] for source,_ in pairs):
            raise RuntimeError("目标已保存，源照片发生变化，源文件保留")
        for source, _ in pairs:
            source.unlink()
        subprocess.run(["sync", "-f", str(source_mount)], check=True, timeout=30)
    return {"files": len(paths)}


def delete_files(paths, mount, source_device):
    with SD_LOCK.open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError("存储正在执行其他操作，请稍后再试") from None
        root = mount / "photo"
        if root.is_symlink() or root.stat().st_dev != source_device:
            raise RuntimeError("照片卷已更换，请重新选择照片")
        for path, (expected, _, _) in paths.items():
            with open_selected(path, expected):
                pass
        staging = Path(tempfile.mkdtemp(prefix=".deleting-", dir=root))
        staged = []
        try:
            # Stage an entire selection on the same volume before removing data.
            try:
                for index, path in enumerate(paths):
                    if file_identity(path.lstat()) != paths[path][0]:
                        raise RuntimeError("照片已变更，请重新选择")
                    target = staging / str(index)
                    path.rename(target)
                    staged.append((path, target))
                subprocess.run(["sync", "-f", str(staging)], check=True, timeout=30)
            except BaseException:
                for path, target in reversed(staged):
                    if not os.path.lexists(path):
                        target.rename(path)
                raise
            for _, target in staged:
                target.unlink()
        finally:
            with contextlib.suppress(OSError):
                staging.rmdir()
        subprocess.run(["sync", "-f", str(root)], check=True, timeout=30)
    return {"files": len(paths)}


def check_zip_capacity(free_bytes, members):
    # ZIP is streamed. Only per-member directory metadata stays in RAM.
    needed = max(32 * 1024 * 1024, 4096 * members)
    if free_bytes < needed:
        raise RuntimeError("可用缓存不足，无法打包，请减少本次选择数量")


def available_memory():
    try:
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemAvailable:"):
                return int(line.split()[1]) * 1024
    except OSError:
        pass
    return 64 * 1024 * 1024


def qr_matrix(value):
    class Code(ctypes.Structure):
        _fields_ = [("version", ctypes.c_int), ("width", ctypes.c_int),
                    ("data", ctypes.POINTER(ctypes.c_ubyte))]
    lib = ctypes.CDLL("libqrencode.so.4")
    lib.QRcode_encodeData.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_int]
    lib.QRcode_encodeData.restype = ctypes.POINTER(Code)
    lib.QRcode_free.argtypes = [ctypes.POINTER(Code)]
    raw = value.encode("utf-8")
    code = lib.QRcode_encodeData(len(raw), raw, 0, 1)
    if not code:
        raise RuntimeError("二维码生成失败")
    try:
        width = code.contents.width
        return ["".join("1" if code.contents.data[y * width + x] & 1 else "0" for x in range(width))
                for y in range(width)]
    finally:
        lib.QRcode_free(code)


def wifi_qr(ssid,password):
    def escape(text):
        return re.sub(r'([\\;,:"])',r'\\\1',text)
    return f"WIFI:T:WPA;S:{escape(ssid)};P:{escape(password)};;"


def share_page(self, token, entries, ssid, identities):
    path_prefix = "/" + token
    total = sum(section[1] for section in identities.values())
    display_size = (f"{total / 1073741824:.2f} GiB" if total >= 1073741824
                    else f"{total / 1048576:.1f} MiB" if total >= 1048576
                    else f"{(total + 1023) // 1024} KiB" if total else "0 B")
    body = f"""<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<meta name="referrer" content="no-referrer">
<title>相册共享 · DigiBack Carrier</title>
<style>
:root{{color-scheme:dark;--page:#151a20;--panel:#212730;--line:#405063;--text:#f2f6fb;--muted:#b2c2d3;
--link:#96cbff;--accent:#0868c5;--on-accent:#fff;--summary:#20384f;
font:100%/1.5 system-ui,-apple-system,"PingFang SC",sans-serif}}
@media(prefers-color-scheme:light){{:root{{color-scheme:light;--page:#e2e8ef;--panel:#f6f8fb;--line:#c1cfe0;--text:#18212b;--muted:#4b627a;--link:#005eb8;--accent:#0865bc;--on-accent:#fff;--summary:#e4eefc}}}}
*{{box-sizing:border-box}}
body{{margin:0;background:var(--page);color:var(--text)}}
header{{padding-top:env(safe-area-inset-top)}}
.bar,main{{padding-inline:max(16px,env(safe-area-inset-left)) max(16px,env(safe-area-inset-right));margin-inline:auto}}
.bar{{min-height:68px;max-width:64rem;display:flex;gap:4px 12px;align-items:center;justify-content:space-between;flex-wrap:wrap}}
.bar strong{{font-size:clamp(1.125rem,5vw,1.5rem)}}
a{{color:var(--link)}}
.control,.download{{min-height:48px;display:inline-flex;align-items:center;justify-content:center;font-weight:650;text-decoration:none}}
.control:hover{{text-decoration:underline}}
main{{max-width:34.5rem;padding-block:clamp(20px,5vh,52px) max(24px,env(safe-area-inset-bottom))}}
article{{min-width:0;background:var(--panel);border:1px solid var(--line);border-radius:22px;padding:clamp(15px,4vw,20px)}}
h1,p,dl,dd{{margin:0}}
h1{{display:flex;align-items:center;gap:14px;font-size:clamp(1.5rem,6vw,2rem);line-height:1.3}}
.summary{{display:flex;align-items:flex-start;justify-content:space-between;gap:4px 12px;flex-wrap:wrap;margin-top:18px;padding:10px 14px;border-radius:16px;background:var(--summary);font-variant-numeric:tabular-nums}}
.summary strong{{font-size:clamp(1.1rem,5vw,1.5rem)}}
.summary span,dt,#download-status{{color:var(--muted)}}
.summary span{{display:block}}
dl{{margin:14px 0 20px;display:grid;grid-template-columns:auto minmax(0,1fr);gap:12px}}
dd{{min-width:0;overflow-wrap:anywhere;text-align:end}}
.download{{width:100%;min-height:56px;padding:10px 14px;border-radius:19px;background:var(--accent);color:var(--on-accent);text-align:center;font-size:clamp(1.25rem,6vw,1.75rem)}}
.download:active{{transform:translateY(1px)}}
svg{{width:22px;height:22px;flex:none;stroke:var(--link);fill:none;stroke-width:1.7;stroke-linecap:round;stroke-linejoin:round}}
a:focus-visible{{outline:3px solid var(--link);outline-offset:3px}}
#download-status{{margin-top:14px;font-size:1rem;overflow-wrap:anywhere}}
@media(forced-colors:active){{.download{{border:1px solid LinkText}}}}
</style><script defer src="{path_prefix}/download.js"></script></head><body>
<header><div class="bar"><strong>DigiBack Carrier</strong><a class="control" href="/">机身控制</a></div></header>
<main><article aria-labelledby="title"><h1 id="title"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 15V2m-5 5 5-5 5 5M7 11H5a2 2 0 0 0-2 2v7a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-7a2 2 0 0 0-2-2h-2"/></svg>相册共享</h1>
<div class="summary"><div><strong>{len(entries)} 个文件</strong><span id="source-size-label">原始大小</span></div><strong aria-describedby="source-size-label">{display_size}</strong></div>
<dl><dt>机身热点</dt><dd><bdi>{html.escape(ssid) or "未提供"}</bdi></dd></dl>
<a class="download" id="share-download" data-source-bytes="{total}" href="{path_prefix}/photos.zip" download>下载 ZIP</a>
<p id="download-status" role="status" aria-live="polite" aria-atomic="true">下载交给浏览器处理。</p>
</article></main></body></html>""".encode()
    self.send_response(200)
    self.send_header("Content-Type", "text/html; charset=utf-8")
    self.send_header("Content-Length", str(len(body)))
    self.send_header("Cache-Control", "no-store")
    self.send_header("Connection", "close")
    self.end_headers()
    self.wfile.write(body)



def stream_zip(self, entries, identities):
    try:
        check_zip_capacity(available_memory(), len(entries))
        # Verify storage still exists before starting the response.
        for path, _ in entries:
            with open_selected(path,identities[path][0]):
                pass
    except (OSError, RuntimeError) as error:
        detail = "所选照片暂不可读取，请返回机身相册重新选择" if isinstance(error, OSError) else str(error)
        body=detail.encode()
        self.send_response(503)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        return
    self.send_response(200)
    self.send_header("Content-Type", "application/zip")
    self.send_header("Content-Disposition", 'attachment; filename="DigiBack-Photos.zip"')
    self.send_header("Cache-Control", "no-store")
    self.send_header("Connection", "close")
    self.send_header("Transfer-Encoding", "chunked")
    self.end_headers()
    try:
        class Stream:
            def write(_, data):
                if data:
                    self.wfile.write(f"{len(data):x}\r\n".encode("ascii"))
                    self.wfile.write(data)
                    self.wfile.write(b"\r\n")
                return len(data)
            def flush(_):
                self.wfile.flush()
        with zipfile.ZipFile(Stream(), "w", compression=zipfile.ZIP_STORED, allowZip64=True) as archive:
            for path, name in entries:
                info = zipfile.ZipInfo(name)
                expected, size, preview = identities[path]
                info.file_size = size
                with (raw_preview(path,expected) if preview else open_selected(path,expected)) as source, archive.open(
                        info,"w",force_zip64=info.file_size>=zipfile.ZIP64_LIMIT) as member:
                    shutil.copyfileobj(source,member,256 * 1024)
        self.wfile.write(b"0\r\n\r\n")
    except (OSError, RuntimeError):
        self.close_connection = True



# Range-capable transfers never cache ZIP payloads, only its framing and offsets.
# A plain GET remains one pass: no initial CRC scan and no temporary ZIP on flash.
RANGE_SOURCE_LIMIT = 128 * 1024 * 1024
RANGE_FILE_LIMIT = 128
RANGE_BLOCK = 256 * 1024


def zip_plan(entries, identities):
    metadata = []  # (archive offset, length, inline bytes or source path)
    class Index:
        size = 0
        payload = False

        def write(self, data):
            length = len(data)
            if not self.payload and length:
                metadata.append((self.size, length, bytes(data)))
            self.size += length
            return length

        def flush(self):
            pass

    index = Index()
    checksum = hashlib.sha256()
    with zipfile.ZipFile(index, "w", compression=zipfile.ZIP_STORED, allowZip64=True) as archive:
        for path, name in entries:
            expected, size, preview = identities[path]
            if preview or size != expected[2]:
                raise ValueError("文件不能按范围下载")
            info = zipfile.ZipInfo(name)
            info.file_size = size
            with open_selected(path, expected) as source, archive.open(info, "w") as member:
                start = index.size
                if size:
                    metadata.append((start, size, path))
                index.payload = True
                while chunk := source.read(RANGE_BLOCK):
                    checksum.update(chunk)
                    member.write(chunk)
                index.payload = False
                if index.size - start != size or file_identity(os.fstat(source.fileno())) != expected:
                    raise RuntimeError("照片已变化，请重新选择")
    for _, _, data in metadata:
        if isinstance(data, bytes):
            checksum.update(data)
    return tuple(metadata), index.size, '"' + checksum.hexdigest() + '"'


def parse_range(value, size):
    # One byte range per request; parallel clients issue independent requests.
    if len(value) > 90:
        raise ValueError()
    m = re.fullmatch(r"bytes=(\d{0,20})-(\d{0,20})", value, re.ASCII)
    if not m or not any(m.groups()):
        raise ValueError()
    left, right = m.groups()
    if left:
        low = int(left)
        high = min(int(right), size - 1) if right else size - 1
    else:
        low, high = max(0, size - int(right)), size - 1
    if not 0 <= low <= high < size:
        raise ValueError()
    return low, high


def zip_headers(self, code, length=None, tag=None, interval=None, ranges="bytes"):
    self.send_response(code)
    self.send_header("Content-Type", "application/zip")
    self.send_header("Content-Disposition", 'attachment; filename="DigiBack-Photos.zip"')
    self.send_header("Accept-Ranges", ranges)
    self.send_header("Cache-Control", "no-store")
    self.send_header("Connection", "close")
    if length is not None:
        self.send_header("Content-Length", str(length))
    if tag:
        self.send_header("ETag", tag)
    if interval:
        self.send_header("Content-Range", interval)
    self.end_headers()


def share_download(self, entries, identities, token):
    head = self.command == "HEAD"
    header = self.headers.get("Range")
    if not self.server.zip_readers.acquire(blocking=False):
        self.send_error(503, "Download busy")
        return
    try:
        if not head and not header:
            return stream_zip(self, entries, identities)
        eligible = (len(entries) <= RANGE_FILE_LIMIT
                    and sum(row[1] for row in identities.values()) <= RANGE_SOURCE_LIMIT
                    and not any(row[2] for row in identities.values()))
        if eligible:
            check_zip_capacity(available_memory(), len(entries))
            for path, _ in entries:
                with open_selected(path, identities[path][0]):
                    pass
            key = (token, tuple((p, n, identities[p]) for p, n in entries))
            with self.server.zip_plan_lock:
                # Four small indexes avoid repeatedly rescanning interleaved downloads.
                # Each holds only framing and file coordinates (no payload or live FDs).
                cache = self.server.zip_plan_cache
                if key not in cache:
                    cache[key] = zip_plan(entries, identities)
                    if len(cache) > 4:
                        cache.popitem(last=False)
                cache.move_to_end(key)
                metadata, size, tag = cache[key]
            # It may have expired/revoked/replaced during the CRC pass.
            renewed = share_session(token)
            if not renewed or renewed[1] != identities:
                return self.send_error(404)
            low, high = 0, size - 1
            partial = not head and header and self.headers.get("If-Range", tag) == tag
            if partial:
                try:
                    low, high = parse_range(header, size)
                except ValueError:
                    return zip_headers(self, 416, 0, tag, f"bytes */{size}")
            zip_headers(self, 206 if partial else 200, high-low+1, tag,
                        f"bytes {low}-{high}/{size}" if partial else None)
            if head:
                return
            try:
                for offset, length, source in metadata:
                    start, end = max(low, offset), min(high+1, offset+length)
                    if start >= end:
                        continue
                    if isinstance(source, bytes):
                        self.wfile.write(source[start-offset:end-offset])
                    else:
                        with open_selected(source, identities[source][0]) as stream:
                            stream.seek(start-offset)
                            remaining = end-start
                            while remaining:
                                chunk = stream.read(min(RANGE_BLOCK, remaining))
                                if not chunk:
                                    raise RuntimeError("照片传输中断")
                                remaining -= len(chunk)
                                # Detect changes before committing the final fragment to the wire.
                                if not remaining and file_identity(os.fstat(stream.fileno())) != identities[source][0]:
                                    raise RuntimeError("照片已变化")
                                self.wfile.write(chunk)
            except (RuntimeError, OSError):
                self.close_connection = True
        elif head:
            zip_headers(self, 200, ranges="none")
        else:
            # RFC permits ignoring Range. Never pretend a generated preview supports it.
            stream_zip(self, entries, identities)
    finally:
        self.server.zip_readers.release()


def share_session(token):
    if not re.fullmatch(r"[a-z0-9]{6}", token):
        return None
    try:
        entry = json.loads((SHARE_SESSIONS / token).read_bytes())
    except (OSError, ValueError):
        return None
    if entry["until"] <= time.monotonic():
        return None
    return entry["ssid"], {Path(path): (tuple(identity), size, preview)
                            for path, identity, size, preview in entry["files"]}


def smart_share(paths):
    check_zip_capacity(available_memory(), len(paths))
    before = network.wifi_status()
    started = not before["hotspot_active"]
    session = None
    try:
        status = network.wifi_action("hotspot-start", {})
        interface = status["hotspot_interface"]
        if not interface:
            raise RuntimeError("热点未开启")
        ip, _ = network.interface_address(interface)
        ssid = status.get("hotspot_live_ssid") or status["hotspot_ssid"]
        password = network.hotspot_password()
        end = time.monotonic() + 900
        SHARE_SESSIONS.mkdir(mode=0o700, exist_ok=True)
        for old in SHARE_SESSIONS.glob("*"):
            if re.fullmatch(r"[a-z0-9]{6}", old.name) and not share_session(old.name):
                old.unlink(missing_ok=True)
        alphabet = string.ascii_lowercase + string.digits
        while True:
            token = "".join(secrets.choice(alphabet) for _ in range(6))
            candidate = SHARE_SESSIONS / token
            try:
                with candidate.open("x"):
                    pass
            except FileExistsError:
                continue
            session = candidate
            break
        network.write_profile(session, json.dumps({"ssid":ssid,"until":end,"files":[
            (str(path), *description) for path, description in paths.items()]}).encode())
        url = f"http://{network.SHARE_HOSTNAME}/{token}"
        ip_url = f"http://{ip}/{token}"
        # Wait for the single portal to pick up the active AP and this session.
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        for _ in range(24):
            try:
                with opener.open(ip_url, timeout=.7) as result:
                    if result.status == 200:
                        break
            except OSError:
                time.sleep(.25)
        else:
            raise RuntimeError("热点已打开，但网页服务未就绪")
        respond({"ready":True,"ssid":ssid,"password":password,"url":url,"ip_url":ip_url,
                 "qr":qr_matrix(url),"wifi_qr":qr_matrix(wifi_qr(ssid,password))})
        while time.monotonic() < end and network.read(network.HOTSPOT_INTERFACE) == interface:
            time.sleep(1)
    finally:
        if session:
            session.unlink(missing_ok=True)
        if started and network.read(network.HOTSPOT_INTERFACE):
            with contextlib.suppress(RuntimeError, OSError):
                network.wifi_action("hotspot-stop", {})


def main():
    import signal
    def stop(*_):
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM, stop)
    try:
        action = sys.argv[1]
        raw = sys.stdin.read(768 * 1024 + 1)
        if len(raw) > 768 * 1024:
            raise ValueError("照片选择数量超限")
        data = json.loads(raw or "{}")
        if action == "control-qr":
            return respond({"qr":qr_matrix(f"http://{network.SHARE_HOSTNAME}/")})
        if action in ("remote-list","remote-save","remote-delete","remote-browse","remote-mkdir","remote-send","remote-probe","remote-conflicts"):
            import remote_storage as remote
            profiles=remote.Profiles(FTP_PROFILES,network.write_profile)
            if action=="remote-list":
                return respond(profiles.summary())
            if action=="remote-save":
                return respond(profiles.change(data))
            if action=="remote-delete":
                return respond(profiles.change(data,delete=True))
            if action=="remote-probe":
                return respond(remote.probe(profiles,data))
            if action=="remote-mkdir":
                return respond(remote.mkdir(profiles,data))
            if action=="remote-browse":
                return respond(remote.browse(profiles,data))
        if action == "ftp-list":
            return respond({"servers": ftp_summary(ftp_profiles())})
        if action == "ftp-save":
            return respond(save_ftp(data))
        if action not in ("move", "delete", "ftp-send", "remote-send", "remote-conflicts", "smart"):
            raise ValueError("照片共享操作无效")
        medium = data.get("medium")
        if medium not in ("internal", "sd"):
            raise ValueError("照片来源无效")
        change_files = action in ("move", "delete")
        with open_volume(medium, writable=change_files) as (mount, fd):
            device = os.fstat(fd).st_dev
            paths = selected_files(data, medium, device, change_files or data.get("raw") is True, names_only=action=="remote-conflicts")
            if action == "move":
                return respond(move_files(paths, medium, device))
            if action == "delete":
                return respond(delete_files(paths, mount, device))
            if action=="remote-conflicts":
                return respond(remote.destination_conflicts(profiles,data,(name for _,name in transfer_entries(paths))))
            if action=="remote-send":
                def entries():
                    for path,name in transfer_entries(paths):
                        identity,length,preview=paths[path]
                        yield name,length,(lambda p=path,i=identity,v=preview: raw_preview(p,i) if v else open_selected(p,i))
                return respond(remote.send(profiles,data,entries(),emit=respond))
            if action == "ftp-send":
                return respond(send_ftp(data, paths))
            smart_share(paths)
    except KeyboardInterrupt:
        pass
    except (OSError, ValueError, RuntimeError, ftplib.Error, subprocess.SubprocessError) as error:
        respond({"error": str(error)})
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
