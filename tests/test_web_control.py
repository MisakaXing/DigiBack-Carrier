import contextlib
import http.client
import importlib.util
import io
import ipaddress
import json
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "modules/storage"), str(ROOT / "tools")]
spec = importlib.util.spec_from_file_location("portal", ROOT / "modules/appliance/web-control.py")
portal = importlib.util.module_from_spec(spec)
spec.loader.exec_module(portal)


class PortalTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.path = Path(self.folder.name)
        self.sessions = self.path / "sessions"
        self.sessions.mkdir()
        sharing = patch.object(portal.album, "SHARE_SESSIONS", self.sessions)
        sharing.start()
        self.addCleanup(sharing.stop)
        self.server = portal.Portal(("127.0.0.1", 0), ipaddress.ip_network("127.0.0.0/24"), "816204")
        self.addCleanup(self.server.server_close)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.addCleanup(self.server.shutdown)
        self.host = "db.link"

    def request(self, path, data=None, cookie=None, host=None, origin=None):
        host = host or self.host
        headers = {"Host": host}
        if data is not None:
            headers["Origin"] = origin or "http://" + host
            headers["Content-Type"] = "application/json"
        if cookie:
            headers["Cookie"] = cookie
        with contextlib.closing(http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=3)) as client:
            client.request("GET" if data is None else "POST", path, None if data is None else json.dumps(data), headers)
            result = client.getresponse()
            return result.status, dict(result.getheaders()), result.read()

    def pair(self):
        code, headers, _ = self.request("/api/pair", {"pin":"816204"})
        self.assertEqual(code, 200)
        self.assertIn("HttpOnly; SameSite=Strict", headers["Set-Cookie"])
        return headers["Set-Cookie"].split(";")[0]

    def test_same_origin_serves_control_and_an_expiring_album_link(self):
        photo = self.path / "photo.IIQ"
        photo.write_bytes(b"raw-client-download")
        entry = {"ssid":"Unit Test", "until":time.monotonic()+20,
                 "files":[[str(photo), portal.album.file_identity(photo.stat()), photo.stat().st_size, False]]}
        (self.sessions / "8a09gw").write_text(json.dumps(entry))
        code, _, body = self.request("/")
        self.assertEqual(code, 200)
        self.assertIn("DigiBack Carrier".encode(), body)
        self.assertEqual(self.request("/8a09gw")[0], 200)
        code, _, body = self.request("/8a09gw/photos.zip", host="127.0.0.1")
        self.assertEqual(code, 200)
        with zipfile.ZipFile(io.BytesIO(body)) as archive:
            self.assertEqual(archive.read("photo.IIQ"), photo.read_bytes())
        with patch.object(portal.album, "open_selected", side_effect=OSError(5, "I/O error", str(photo))):
            code, _, body = self.request("/8a09gw/photos.zip")
            self.assertEqual(code, 503)
            self.assertIn("所选照片暂不可读取".encode(), body)
            self.assertNotIn(str(photo).encode(), body)
        self.assertEqual(self.request("/000000")[0], 404)
        entry["until"] = time.monotonic()
        (self.sessions / "8a09gw").write_text(json.dumps(entry))
        self.assertEqual(self.request("/8a09gw")[0], 404)
        self.assertEqual(self.request("/")[0], 200)

    def test_capture_commands_require_pin_and_same_origin(self):
        self.assertEqual(self.request("/", host="different.local")[0], 403)
        self.assertEqual(self.request("/api/state")[0], 401)
        self.assertEqual(self.request("/api/pair", {"pin":"000000"})[0], 403)
        self.assertEqual(self.request("/api/pair", {"pin":"816204"}, origin="http://different.local")[0], 403)
        cookie = self.pair()
        with patch.object(self.server.camera, "call", return_value={}):
            code, _, body = self.request("/api/state", cookie=cookie)
            self.assertEqual(code, 200)
            self.assertEqual(json.loads(body)["hotspot"], "仅本地控制")
        updates = {"action":"iso", "value":200}
        with patch.object(self.server.camera, "call", return_value={"iso":200}) as call:
            self.assertEqual(self.request("/api/control", updates)[0], 401)
            self.assertEqual(self.request("/api/control", updates, cookie, origin="http://different.local")[0], 403)
            self.assertEqual(self.request("/api/control", {"action":"invalid"}, cookie)[0], 404)
            self.assertEqual(self.request("/api/control", updates, cookie)[0], 200)
            call.assert_called_once_with(updates)
        with patch.object(self.server.camera, "call", return_value={"error":"正在曝光"}):
            self.assertEqual(self.request("/api/control", {"action":"arm"}, cookie)[0], 409)
        with patch.object(self.server.camera, "call", side_effect=OSError(2, "missing", "/run/phaseone/control.sock")):
            code, _, body = self.request("/api/control", updates, cookie)
            self.assertEqual(code, 503)
            self.assertEqual(json.loads(body)["error"], "相机控制暂不可用，请稍后重试")

    def test_album_display_prefers_jpeg_and_original_is_on_demand(self):
        from PIL import Image
        mount = self.path / "media"
        pictures = mount / "photo" / "202611"
        pictures.mkdir(parents=True)
        image = pictures / "H25-sample.jpg"
        Image.new("RGB", (900, 600), "blue").save(image)
        (pictures / "H25-sample.IIQ").write_bytes(b"original raw")
        (pictures / "redirect.jpg").symlink_to(image)
        @contextlib.contextmanager
        def open_volume(medium):
            import os
            fd = os.open(mount, os.O_RDONLY)
            try:
                yield mount, fd
            finally:
                os.close(fd)
        cookie = self.pair()
        with patch.object(portal.album, "open_volume", side_effect=open_volume):
            code, _, body = self.request("/api/photos?medium=internal", cookie=cookie)
            self.assertEqual(code, 200)
            items = json.loads(body)["photos"]
            self.assertEqual(len(items), 1)
            self.assertTrue(items[0]["raw"])
            route = "/api/photo/internal/" + items[0]["id"]
            self.assertEqual(self.request(route + "/thumb")[0], 401)
            code, _, thumbnail = self.request(route + "/thumb", cookie=cookie)
            self.assertEqual(code, 200)
            with Image.open(io.BytesIO(thumbnail)) as preview:
                self.assertEqual(preview.width, 320)
            code, headers, full = self.request(route + "/full", cookie=cookie)
            self.assertEqual(code, 200)
            self.assertNotIn("Content-Disposition", headers)
            self.assertEqual(full, image.read_bytes())
            self.assertEqual(self.request(route + "/original", cookie=cookie)[2], image.read_bytes())
            self.assertEqual(self.request(route + "/raw", cookie=cookie)[2], b"original raw")


if __name__ == "__main__":
    unittest.main()
