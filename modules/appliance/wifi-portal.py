#!/usr/bin/env python3
"""Check a station connection and open its login in a temporary Chromium session."""
import argparse
import ctypes
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time
import uuid

LOGIN_URL = "http://network-test.debian.org/nm"
HOTSPOT_UUID = "978ac455-5c99-48bb-8f5f-71d357ec1f26"
BROWSER = "/usr/lib/chromium/chromium-bin"


def on_station(interface, profile):
    if not re.fullmatch(r"[\w.-]{1,15}", interface, re.ASCII) or str(uuid.UUID(profile)) != profile or profile == HOTSPOT_UUID:
        return False
    result = subprocess.run(["nmcli", "-t", "-f", "DEVICE,TYPE,UUID", "connection", "show", "--active"],
                            capture_output=True, text=True, timeout=4, env={**os.environ, "LC_ALL": "C"})
    active = set(result.stdout.splitlines())
    return result.returncode == 0 and any(f"{interface}:{kind}:{profile}" in active for kind in ("wifi", "802-11-wireless"))


SECOND_PROBE = "http://connectivitycheck.platform.hicloud.com/generate_204"


def probe_url(interface, url):
    # A portal can serve a large login document. Inspect only its headers and prefix.
    with subprocess.Popen(["curl", "-q", "--silent", "--noproxy", "*", "--max-time", "5",
                           "--interface", interface, "--include", url],
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as probe:
        prefix = probe.stdout.read(16384)
        probe.stdout.close()
        probe.wait(timeout=7)
    header, _, body = prefix.partition(b"\r\n\r\n")
    parts = header.split(b"\r\n", 1)[0].split()
    code = parts[1] if len(parts) > 1 else b""
    if (url == LOGIN_URL and code == b"200" and body.strip() == b"NetworkManager is online"
            or url == SECOND_PROBE and code == b"204"):
        return "online"
    if code in (b"301", b"302", b"303", b"307", b"308", b"511") or (
            code == b"200" and re.search(rb"<form\b|http-equiv=[\"']?refresh", body, re.I)):
        return "portal"
    return "limited"


def connectivity(interface):
    candidate = None
    for url in (LOGIN_URL, SECOND_PROBE):
        state = probe_url(interface, url)
        if state == "online":
            return "online", None
        if state == "portal" and candidate is None:
            candidate = url
    return ("portal", candidate) if candidate else ("limited", None)


def browser_window(pid):
    # There is no window manager on the appliance. Select only this browser's window.
    tree = subprocess.check_output(["xwininfo", "-root", "-children"], text=True, timeout=2)
    for row in tree.splitlines():
        match = re.match(r"\s*(0x[0-9a-f]+)\s", row, re.I)
        if match and re.search(r' "Chromium(?:-browser)?"\)', row, re.I):
            xid = match.group(1)
            owner = subprocess.run(["xprop", "-id", xid, "_NET_WM_PID"], capture_output=True, text=True, timeout=2)
            if owner.stdout.strip().endswith(f" = {pid}"):
                return int(xid, 16)
    return 0


class TouchKeys:
    """Deliver keys to the active portal window using the board's XKB layout."""
    def __init__(self, Gdk):
        self.gdk = Gdk
        x11 = ctypes.CDLL("libX11.so.6")
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XOpenDisplay.restype = ctypes.c_void_p
        self.display = x11.XOpenDisplay(None)
        if not self.display:
            raise RuntimeError("无法连接板端显示")
        self.xtest = ctypes.CDLL("libXtst.so.6")
        self.xtest.XTestFakeKeyEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
        self.flush = x11.XSync
        self.flush.argtypes = [ctypes.c_void_p, ctypes.c_int]

    def send(self, name, window):
        if not window:
            return
        gdk = self.gdk
        key = gdk.unicode_to_keyval(ord(name)) if len(name) == 1 else gdk.keyval_from_name(name)
        keymap = gdk.Keymap.get_for_display(gdk.Display.get_default())
        _, entries = keymap.get_entries_for_keyval(key)
        entry = next((e for e in entries if e.group == 0 and e.level in (0, 1)), None)
        if entry is None:
            return
        window.focus(gdk.CURRENT_TIME)
        window.get_display().sync()
        shift = keymap.get_entries_for_keyval(gdk.KEY_Shift_L)[1][0].keycode
        sequence = [(entry.keycode, 1), (entry.keycode, 0)]
        if entry.level:
            sequence = [(shift, 1), *sequence, (shift, 0)]
        for code, down in sequence:
            self.xtest.XTestFakeKeyEvent(self.display, code, down, 0)
        self.flush(self.display, False)


def show_login(interface, profile, login_url):
    if os.geteuid() == 0:
        raise RuntimeError("网页认证需要普通用户会话")
    from pwd import getpwuid
    account = getpwuid(os.getuid())
    os.environ.update(DISPLAY=":0", XAUTHORITY=f"{account.pw_dir}/.Xauthority",
                      XDG_RUNTIME_DIR=f"/run/user/{account.pw_uid}", GDK_BACKEND="x11", LC_ALL="C.UTF-8")
    import gi
    gi.require_version("Gtk", "3.0")
    gi.require_version("GdkX11", "3.0")
    from gi.repository import Gdk, GdkX11, GLib, Gtk
    if not Gtk.init_check()[0]:
        raise RuntimeError("无法打开板端显示")
    display = Gdk.Display.get_default()
    area = display.get_monitor(0).get_geometry()
    keys = TouchKeys(Gdk)
    bar = Gtk.Window(type=Gtk.WindowType.POPUP)
    bar.set_accept_focus(False)
    box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
    bar.add(box)
    actions = Gtk.Box(homogeneous=True, spacing=4)
    keyboard = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=3)
    box.pack_start(actions, False, False, 0)
    box.pack_start(keyboard, False, False, 0)
    height = max(42, min(68, area.height // 14))
    window = None
    layout = 0
    failed = False

    def button(row, label, callback):
        item = Gtk.Button(label=label)
        item.set_can_focus(False)
        item.set_size_request(-1, height)
        item.connect("clicked", lambda _: callback())
        row.pack_start(item, True, True, 0)

    def resize():
        h = box.get_preferred_height()[1]
        bar.resize(area.width, h)
        bar.move(area.x, area.y + area.height - h)
        if window:
            window.move_resize(area.x, area.y, area.width, max(100, area.height - h))
        if bar.get_window():
            bar.get_window().raise_()
        return False

    def key_layout(which):
        nonlocal layout
        layout = which
        for child in keyboard.get_children():
            child.destroy()
        lines = (("1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"),
                 ("1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"),
                 ("!@#$%^&*()", "-_+=[]{}|", ":;\"'<>?,.", "/\\`~"))[which]
        for line in lines:
            row = Gtk.Box(homogeneous=True, spacing=3)
            keyboard.pack_start(row, False, False, 0)
            for ch in line:
                button(row, ch, lambda key=ch: keys.send(key, window))
        row = Gtk.Box(homogeneous=True, spacing=3)
        keyboard.pack_start(row, False, False, 0)
        button(row, "大小写", lambda: key_layout(0 if layout == 1 else 1))
        button(row, "符号", lambda: key_layout(0 if layout == 2 else 2))
        for name, key in (("空格", " "), ("删除", "BackSpace"), ("下一项", "Tab"), ("回车", "Return")):
            button(row, name, lambda k=key: keys.send(k, window))
        keyboard.show_all()
        GLib.idle_add(resize)

    def toggle():
        if keyboard.get_visible():
            keyboard.hide()
            resize()
        else:
            key_layout(0)

    button(actions, "返回 Wi-Fi", Gtk.main_quit)
    button(actions, "触摸键盘", toggle)
    bar.show_all()
    keyboard.hide()
    resize()
    for sig in (signal.SIGTERM, signal.SIGINT):
        GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, sig, lambda: (Gtk.main_quit(), False)[1])

    with tempfile.TemporaryDirectory(prefix="wifi-login-", dir=os.environ["XDG_RUNTIME_DIR"]) as home:
        env = {"HOME": home, "PATH": "/usr/bin:/bin", "LD_LIBRARY_PATH": str(Path(BROWSER).parent),
               **{k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "XDG_RUNTIME_DIR", "LC_ALL")}}
        browser = subprocess.Popen([BROWSER, f"--user-data-dir={home}/profile", "--no-first-run",
                                    "--no-default-browser-check", "--disable-sync", "--disable-background-networking",
                                    "--disable-component-update", "--disable-gpu", "--ozone-platform=x11",
                                    "--password-store=basic", "--disable-session-crashed-bubble", f"--app={login_url}"],
                                   env=env, cwd=home, start_new_session=True,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        start = time.monotonic()

        def watch():
            nonlocal window, failed
            if browser.poll() is not None or (not window and time.monotonic() - start > 25):
                failed = not window
                Gtk.main_quit()
                return False
            if not window:
                xid = browser_window(browser.pid)
                if xid:
                    window = GdkX11.X11Window.foreign_new_for_display(display, xid)
                    resize()
                    window.focus(Gdk.CURRENT_TIME)
            return True

        def watch_network():
            try:
                if on_station(interface, profile):
                    return True
            except (OSError, subprocess.SubprocessError):
                pass
            Gtk.main_quit()
            return False

        GLib.timeout_add(350, watch)
        GLib.timeout_add_seconds(3, watch_network)
        try:
            Gtk.main()
        finally:
            if browser.poll() is None:
                browser.terminate()
                try:
                    browser.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    os.killpg(browser.pid, signal.SIGKILL)
                    browser.wait()
            bar.destroy()
        if failed:
            raise RuntimeError("Chromium 启动失败")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("check", "open"))
    parser.add_argument("interface")
    parser.add_argument("profile")
    parser.add_argument("url", nargs="?", choices=(LOGIN_URL, SECOND_PROBE), default=LOGIN_URL)
    args = parser.parse_args()
    try:
        if not on_station(args.interface, args.profile):
            sys.exit(1)
        if args.action == "check":
            state, url = connectivity(args.interface)
            print(state, url or "")
        else:
            show_login(args.interface, args.profile, args.url)
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
