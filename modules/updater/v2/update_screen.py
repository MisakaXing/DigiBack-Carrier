"""Standalone X11 update screen. Its systemd unit survives the viewer restart."""
from pathlib import Path
import threading
import gi

gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk, Pango


def brand_mark(width):
    art = Path("/userdata/phaseone/app/current/share/boot-splash.jpg")
    source = GdkPixbuf.Pixbuf.new_from_file_at_scale(str(art), 1280, 720, False)
    # Reuse the camera mark and wordmark from the shipping boot art as a
    # transparent layer. The old loading indicator is outside this crop.
    mark = source.new_subpixbuf(406, 174, 468, 258)
    rgb, stride = mark.get_pixels(), mark.get_rowstride()
    pixels = bytearray()
    for y in range(mark.get_height()):
        for x in range(mark.get_width()):
            offset = y*stride + x*3
            r, g, b = rgb[offset:offset+3]
            peak = max(r, g, b)
            alpha = max(0, peak-24)*255//231
            if alpha:
                pixels.extend((max(0, r-24)*255//(peak-24), max(0, g-24)*255//(peak-24),
                               max(0, b-24)*255//(peak-24), alpha))
            else:
                pixels.extend((0, 0, 0, 0))
    artwork = GdkPixbuf.Pixbuf.new_from_bytes(GLib.Bytes.new(bytes(pixels)), GdkPixbuf.Colorspace.RGB,
                                               True, 8, 468, 258, 468*4)
    return artwork.scale_simple(width, round(width*258/468), GdkPixbuf.InterpType.BILINEAR)


def create_screen():
    area = Gdk.Display.get_default().get_monitor(0).get_geometry()
    scale = max(.55, min(area.width/1920, area.height/1080))
    width = min(round(680*scale), area.width-48)
    win = Gtk.Window(type=Gtk.WindowType.POPUP)
    win.set_title("DigiBack 软件更新")
    win.set_name("update-screen")
    win.set_keep_above(True)
    win.move(area.x, area.y)
    win.set_default_size(area.width, area.height)

    content = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
    content.set_halign(Gtk.Align.CENTER)
    content.set_valign(Gtk.Align.CENTER)
    content.set_size_request(width, -1)
    win.add(content)

    mark = Gtk.Image.new_from_pixbuf(brand_mark(min(round(415*scale), width)))
    mark.set_margin_bottom(round(30*scale))
    content.pack_start(mark, False, False, 0)
    title = Gtk.Label(label="正在更新软件")
    title.set_name("update-title")
    title.set_margin_bottom(round(44*scale))
    content.pack_start(title, False, False, 0)

    row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
    stage, percent = Gtk.Label(), Gtk.Label()
    stage.set_name("update-stage")
    stage.set_xalign(0)
    stage.set_ellipsize(Pango.EllipsizeMode.END)
    percent.set_name("update-percent")
    percent.set_width_chars(5)
    percent.set_xalign(1)
    row.pack_start(stage, True, True, 0)
    row.pack_end(percent, False, False, 0)
    content.pack_start(row, False, False, 0)

    bar = Gtk.ProgressBar()
    bar.set_margin_top(round(13*scale))
    content.pack_start(bar, False, False, 0)
    hint = Gtk.Label(label="请勿关机或断开电源")
    hint.set_name("update-hint")
    hint.set_line_wrap(True)
    hint.set_line_wrap_mode(Pango.WrapMode.WORD_CHAR)
    hint.set_max_width_chars(34)
    hint.set_justify(Gtk.Justification.CENTER)
    hint.set_margin_top(round(31*scale))
    content.pack_start(hint, False, False, 0)

    css = Gtk.CssProvider()
    css.load_from_data(f"""
        #update-screen {{background-image:linear-gradient(153deg,#161c28 0%,#10141d 47%,#090d14 100%);}}
        #update-title {{color:#f1f4fa;font-size:{round(43*scale)}px;font-weight:600;}}
        #update-stage {{color:#c3cddf;font-size:{round(25*scale)}px;}}
        #update-percent {{color:#a7d1ff;font-size:{round(26*scale)}px;font-weight:600;font-feature-settings:"tnum";}}
        #update-hint {{color:#98a7bf;font-size:{round(23*scale)}px;}}
        progressbar trough, progressbar progress {{min-height:{max(5,round(9*scale))}px;border-radius:8px;border:0;box-shadow:none;}}
        progressbar trough {{background:#293446;}}
        progressbar progress {{background-image:linear-gradient(to right,#4389e6,#79bdff);}}
        .update-success progress {{background:#55c59c;}}
        .update-failed progress {{background:#e89480;}}
    """.encode())
    Gtk.StyleContext.add_provider_for_screen(win.get_screen(), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
    return win, title, stage, percent, bar, hint


def run(apply):
    if not Gtk.init_check()[0]:
        raise RuntimeError("无法显示更新进度，已停止更新")
    win, title, stage, percent_label, bar, hint = create_screen()
    progress_state = (0, "正在准备更新")
    result = None
    lock = threading.Lock()

    def progress(percent, message):
        nonlocal progress_state
        with lock:
            progress_state = (percent, message)

    def worker():
        nonlocal result
        try:
            outcome = (0, apply(progress))
        except Exception as error:
            outcome = (1, str(error))
        with lock:
            result = outcome

    def refresh():
        with lock:
            percent, message = progress_state
            done = result
        win.get_window().raise_()
        if done is None:
            stage.set_text(message)
            percent_label.set_text(f"{percent}%")
            bar.set_fraction(percent / 100)
            return True
        failed, detail = done
        title.set_text("更新未完成" if failed else "更新完成")
        stage.set_text("即将返回主界面" if failed else "已安装 "+detail)
        percent_label.set_text("" if failed else "100%")
        bar.set_fraction(percent/100 if failed else 1)
        bar.get_style_context().add_class("update-failed" if failed else "update-success")
        hint.set_text(detail if failed else "即将返回主界面")
        GLib.timeout_add(5500 if failed else 1300, Gtk.main_quit)
        return False

    thread = threading.Thread(target=worker)
    win.show_all()
    refresh()
    # Present the first frame before testing or writing the update.
    GLib.timeout_add(150, lambda: (thread.start(), False)[1])
    GLib.timeout_add(80, refresh)
    Gtk.main()
    thread.join()
    win.destroy()
    return result[0]
