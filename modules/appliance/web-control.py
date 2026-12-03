#!/usr/bin/env python3
"""DigiBack's hotspot-only HTTP service and on-device control bridge."""
import argparse
import contextlib
import hashlib
import hmac
from http import cookies
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import io
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import selectors
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import parse_qs, quote, urlsplit

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("album_transport", ROOT / "album-share.py")
album = importlib.util.module_from_spec(spec)
spec.loader.exec_module(album)
network = album.network


class Camera:
    def __init__(self):
        self.lock = threading.Lock()
        self.sequence = 0
        self.responses = b""

    def call(self, request):
        if not self.lock.acquire(timeout=2):
            raise RuntimeError("相机正忙，请稍后重试")
        try:
            self.sequence += 1
            sequence = self.sequence
            print(json.dumps({"request": request, "id": sequence}), flush=True)
            with selectors.DefaultSelector() as events:
                events.register(sys.stdin, selectors.EVENT_READ)
                deadline = time.monotonic() + 3
                while (remaining := deadline - time.monotonic()) > 0:
                    if b"\n" not in self.responses:
                        if not events.select(remaining):
                            break
                        chunk = os.read(sys.stdin.fileno(), 16384)
                        if not chunk:
                            break
                        self.responses += chunk
                        if b"\n" not in self.responses:
                            if len(self.responses) > 16384:
                                raise RuntimeError("相机返回了过长的状态")
                            continue
                    line, self.responses = self.responses.split(b"\n", 1)
                    result = json.loads(line)
                    if result.get("id") == sequence:
                        return result["result"]
            raise RuntimeError("相机没有及时响应")
        finally:
            self.lock.release()


class Catalog:
    def __init__(self):
        self.secret = secrets.token_bytes(32)
        self.media = {}
        self.lock = threading.Lock()
        self.decode = threading.BoundedSemaphore(1)
        self.full_decode = threading.BoundedSemaphore(1)

    def photos(self, medium):
        with self.lock:
            cached = self.media.get(medium)
            if cached and time.monotonic() - cached[0] < 8:
                return cached[1]
            groups = {}
            try:
                with album.open_volume(medium) as (mount, fd):
                    device = os.fstat(fd).st_dev
                    for root in (mount / "photo", mount / "photos"):
                        if not root.is_dir() or root.is_symlink():
                            continue
                        for folder, dirs, files in os.walk(root):
                            dirs[:] = [name for name in dirs if not name.startswith(".")]
                            for name in files:
                                path = Path(folder) / name
                                suffix = path.suffix.lower()
                                if name.startswith(".") or suffix not in (".jpg", ".jpeg", ".iiq"):
                                    continue
                                try:
                                    info = path.lstat()
                                except OSError:
                                    continue
                                if info.st_dev != device or not stat.S_ISREG(info.st_mode):
                                    continue
                                group = groups.setdefault((folder, path.stem.casefold()), {"date":0})
                                key = "raw" if suffix == ".iiq" else "jpeg"
                                if key not in group or suffix == ".jpg":
                                    group[key] = (path, album.file_identity(info))
                                group["date"] = max(group["date"], info.st_mtime_ns)
            except (OSError, RuntimeError):
                groups.clear()
            rows = {}
            for photo in sorted(groups.values(), key=lambda value: value["date"], reverse=True):
                path, identity = photo.get("jpeg") or photo["raw"]
                identifier = hmac.new(self.secret, os.fsencode(path) + repr(identity).encode(), hashlib.sha256)
                rows[identifier.hexdigest()[:24]] = photo
            self.media[medium] = time.monotonic(), rows
            return rows

    def media_for(self, medium, identifier):
        row = self.photos(medium).get(identifier)
        if row is None:
            raise FileNotFoundError("找不到这张照片，请刷新相册")
        return row


class Portal(ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, address, subnet, pin, camera=None):
        super().__init__(address, Request)
        self.subnet = subnet
        self.hosts = {network.SHARE_HOSTNAME, address[0]}
        self.pin = pin
        self.camera = camera if camera is not None else Camera()
        self.catalog = Catalog()
        self.requests = threading.BoundedSemaphore(8)
        self.auth = threading.Lock()
        self.sessions = {}
        self.attempts = []

    def get_request(self):
        client, address = super().get_request()
        client.settimeout(16)
        return client, address

    def process_request(self, request, address):
        if self.requests.acquire(blocking=False):
            try:
                super().process_request(request, address)
            except Exception:
                self.requests.release()
                raise
        else:
            self.shutdown_request(request)

    def process_request_thread(self, request, address):
        try:
            super().process_request_thread(request, address)
        finally:
            self.requests.release()

    def pair(self, pin):
        with self.auth:
            now = time.monotonic()
            self.attempts = [value for value in self.attempts if now - value < 300]
            if len(self.attempts) >= 12:
                raise PermissionError("尝试次数过多，请五分钟后再试")
            if not re.fullmatch(r"[0-9]{6}", pin) or not hmac.compare_digest(pin, self.pin):
                self.attempts.append(now)
                raise PermissionError("控制验证码不正确")
            self.sessions = {key: expiry for key, expiry in self.sessions.items() if expiry > now}
            if len(self.sessions) >= 16:
                self.sessions.pop(next(iter(self.sessions)))
            session = secrets.token_urlsafe(32)
            self.sessions[session] = now + 8 * 3600
            return session


class Request(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def handle_one_request(self):
        try:
            super().handle_one_request()
        except (OSError, TimeoutError):
            self.close_connection = True

    def end_headers(self):
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy", "default-src 'self'; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'")
        super().end_headers()

    def local(self):
        self.close_connection = True
        self.host = self.headers.get("Host", "").lower()
        return (self.host.removesuffix(":80") in self.server.hosts
                and ipaddress.ip_address(self.client_address[0]) in self.server.subnet)

    def authorized(self):
        jar = cookies.SimpleCookie()
        try:
            jar.load(self.headers.get("Cookie", ""))
        except cookies.CookieError:
            return False
        token = jar.get("digiback")
        with self.server.auth:
            return token is not None and self.server.sessions.get(token.value, 0) > time.monotonic()

    def body(self, content, mime, code=200, **headers):
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(content)))
        self.send_header("Connection", "close")
        self.send_header("Cache-Control", "no-store")
        for key, value in headers.items():
            self.send_header(key.replace("_", "-"), value)
        self.end_headers()
        self.wfile.write(content)

    def result(self, data, code=200, **headers):
        self.body(json.dumps(data, ensure_ascii=False).encode(), "application/json; charset=utf-8", code, **headers)

    def static(self, filename, mime):
        self.body((ROOT / "web" / filename).read_bytes(), mime)

    def catalog(self, query):
        medium = query.get("medium", ["internal"])[0]
        if medium not in ("internal", "sd"):
            raise ValueError("未知存储")
        offset = max(0, min(500000, int(query.get("offset", ["0"])[0])))
        rows = self.server.catalog.photos(medium)
        items = [{"id": key, "name": (photo.get("raw") or photo["jpeg"])[0].stem,
                  "raw": "raw" in photo, "date": photo["date"] // 1_000_000}
                 for key, photo in list(rows.items())[offset:offset+36]]
        self.result({"photos": items, "more": offset + len(items) < len(rows)})

    def stream_photo(self, stream, mime, length, filename=None):
        self.send_response(200)
        self.send_header("Content-Type", mime)
        if filename is not None:
            self.send_header("Content-Disposition", "attachment; filename*=UTF-8''" + quote(filename, safe=""))
        self.send_header("Content-Length", str(length))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.end_headers()
        shutil.copyfileobj(stream, self.wfile, 128 * 1024)

    def full_raw(self, path, identity, download):
        program = ROOT.parents[1] / "bin" / "phaseone-full-preview"
        if not program.is_file():
            raise RuntimeError("全分辨率显影组件不可用")
        if not self.server.catalog.full_decode.acquire(blocking=False):
            raise RuntimeError("正在显影另一张照片")
        try:
            with album.open_selected(path, identity) as source, tempfile.TemporaryFile(dir="/var/tmp") as output:
                try:
                    subprocess.run([str(program), "/proc/self/fd/0"], stdin=source, stdout=output,
                                   stderr=subprocess.DEVNULL, check=True, timeout=110,
                                   env=dict(os.environ, OMP_NUM_THREADS="2"))
                except (OSError, subprocess.SubprocessError) as error:
                    raise RuntimeError("无法生成全分辨率预览") from error
                length = output.seek(0, os.SEEK_END)
                output.seek(0)
                if length < 4 or output.read(2) != b"\xff\xd8":
                    raise RuntimeError("全分辨率预览无效")
                output.seek(0)
                self.stream_photo(output, "image/jpeg", length, path.with_suffix(".jpg").name if download else None)
        finally:
            self.server.catalog.full_decode.release()

    def photo(self, medium, identifier, purpose):
        row = self.server.catalog.media_for(medium, identifier)
        if purpose == "raw":
            if "raw" not in row:
                raise FileNotFoundError("这张照片没有 IIQ")
            path, identity = row["raw"]
        else:
            path, identity = row.get("jpeg") or row["raw"]
        with album.open_volume(medium):
            if purpose == "raw" or (purpose in ("full", "original") and "jpeg" in row):
                with album.open_selected(path, identity) as source:
                    self.stream_photo(source, "application/octet-stream" if purpose == "raw" else "image/jpeg",
                                      identity[2], path.name if purpose != "full" else None)
                return
            if purpose in ("full", "original"):
                return self.full_raw(path, identity, purpose == "original")
            if not self.server.catalog.decode.acquire(timeout=4):
                raise RuntimeError("正在生成其他预览，请稍后重试")
            try:
                from PIL import Image, ImageOps
                limit = 320 if purpose == "thumb" else 1440
                source = album.raw_preview(path, identity) if "jpeg" not in row else album.open_selected(path, identity)
                with source as stream, Image.open(stream) as image:
                    image.draft("RGB", (limit, limit))
                    image.thumbnail((limit, limit))
                    output = io.BytesIO()
                    ImageOps.exif_transpose(image).convert("RGB").save(output, "JPEG", quality=82)
                self.body(output.getbuffer(), "image/jpeg")
            finally:
                self.server.catalog.decode.release()

    def do_GET(self):
        if not self.local():
            return self.send_error(403)
        route = urlsplit(self.path)
        path = route.path
        try:
            if path == "/":
                return self.static("index.html", "text/html; charset=utf-8")
            if path == "/portal.css":
                return self.static("portal.css", "text/css; charset=utf-8")
            if path == "/portal.js":
                return self.static("portal.js", "text/javascript; charset=utf-8")
            if share := re.fullmatch(r"/([a-z0-9]{6})(/photos\.zip|/)?", path):
                token, action = share.groups()
                selection = album.share_session(token)
                if not selection:
                    return self.send_error(404)
                ssid, files = selection
                entries = album.transfer_entries(files)
                if action == "/photos.zip":
                    return album.share_download(self, entries, files)
                return album.share_page(self, token, entries, ssid, files)
            if not self.authorized():
                return self.result({"error": "请先在机身上查看控制验证码"}, 401)
            if path == "/api/state":
                result = self.server.camera.call({"action":"state"})
                result["hotspot"] = "仅本地控制"
                return self.result(result)
            if path == "/api/photos":
                return self.catalog(parse_qs(route.query))
            if photo := re.fullmatch(r"/api/photo/(internal|sd)/([a-f0-9]{24})/(thumb|preview|full|original|raw)", path):
                return self.photo(*photo.groups())
            self.send_error(404)
        except FileNotFoundError:
            self.send_error(404)
        except ValueError:
            self.result({"error": "请求格式无效"}, 400)
        except (OSError, RuntimeError):
            self.result({"error": "相机或存储暂不可用，请重试"}, 503)

    def do_POST(self):
        if not self.local() or self.headers.get("Origin") != f"http://{self.host}":
            return self.send_error(403)
        try:
            size = int(self.headers.get("Content-Length", "0"))
            if not 0 < size <= 1024 or self.headers.get_content_type() != "application/json":
                raise ValueError()
            data = json.loads(self.rfile.read(size))
            if not isinstance(data, dict):
                raise ValueError()
            if self.path == "/api/pair":
                pin = data.get("pin")
                if not isinstance(pin, str):
                    raise ValueError()
                token = self.server.pair(pin)
                return self.result({"ok": True}, Set_Cookie=f"digiback={token}; Path=/; HttpOnly; SameSite=Strict")
            if not self.authorized():
                return self.result({"error": "控制授权已失效，请重新连接"}, 401)
            if self.path == "/api/control" and data.get("action") in ("iso", "wb", "mode", "arm", "single"):
                result = self.server.camera.call(data)
                return self.result(result, 409 if result.get("error") else 200)
            self.send_error(404)
        except ValueError:
            self.result({"error": "请求格式无效"}, 400)
        except PermissionError as error:
            self.result({"error": str(error)}, 403)
        except OSError:
            self.result({"error": "相机控制暂不可用，请稍后重试"}, 503)
        except RuntimeError as error:
            self.result({"error": str(error)}, 503)


def serve(pin, port):
    # Recover a hotspot already running when the application is upgraded.
    interface = None
    try:
        interface = next((name for name, profile in network.active_connections().items()
                          if profile == network.HOTSPOT_UUID), None)
        if interface:
            network.wifi_action("hotspot-start", {})
    except (OSError, RuntimeError, ValueError) as error:
        if interface:
            network.publish_hotspot({"hotspot_interface": interface})
        print(f"无法更新现有热点: {error}", file=sys.stderr, flush=True)
    camera = Camera()
    server = None
    address = None
    while True:
        interface = network.read(network.HOTSPOT_INTERFACE)
        found = None
        if re.fullmatch(r"[a-zA-Z0-9_.-]{1,15}", interface):
            with contextlib.suppress(OSError, RuntimeError, ValueError, subprocess.SubprocessError):
                if network.active_connections().get(interface) == network.HOTSPOT_UUID:
                    found = network.interface_address(interface)
        if found != address:
            if server:
                server.shutdown()
                server.server_close()
                server = None
            address = None
            if found:
                ip, prefix = found
                try:
                    server = Portal((str(ip), port), ipaddress.ip_network(f"{ip}/{prefix}", strict=False), pin, camera)
                except OSError as error:
                    print(f"无法启动热点网页服务: {error}", file=sys.stderr, flush=True)
                else:
                    address = found
                    threading.Thread(target=server.serve_forever, daemon=True).start()
        time.sleep(2)


if __name__ == "__main__":
    arguments = argparse.ArgumentParser()
    arguments.add_argument("--port", type=int, default=80)
    options = arguments.parse_args()
    code = sys.stdin.buffer.readline(16).strip().decode("ascii")
    if not re.fullmatch(r"[0-9]{6}", code):
        sys.exit("控制验证码无效")
    serve(code, options.port)
