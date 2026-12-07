#!/usr/bin/env python3
"""
RMX2111 Boot-Switch GUI for Phosh (GTK3 / Wayland).
Installed at: /usr/local/bin/switch-to-android-gui
"""

import os
import subprocess
import sys
import threading

import gi
gi.require_version("Gtk", "3.0")
from gi.repository import Gdk, GLib, Gtk  # noqa: E402

SCRIPT_PATH = "/usr/local/sbin/boot-switch"

CSS = b"""
window {
    background-color: #0d1117;
    color: #e6edf3;
}
.title-label {
    font-size: 22px;
    font-weight: 700;
    color: #e6edf3;
}
.subtitle-label {
    font-size: 13px;
    color: #8b949e;
}
.badge {
    border-radius: 10px;
    padding: 10px 14px;
    font-size: 14px;
    font-weight: 700;
    color: #ffffff;
    background-color: #21262d;
}
.badge-linux { background-color: #1f6feb; }
.badge-android { background-color: #238636; }
.badge-warn { background-color: #9e6a03; }
.badge-err { background-color: #da3633; }
.info-card {
    background-color: #161b22;
    border: 1px solid #30363d;
    border-radius: 12px;
    padding: 12px 14px;
}
.info-key {
    font-size: 13px;
    color: #8b949e;
}
.info-val {
    font-family: monospace;
    font-size: 13px;
    color: #e6edf3;
}
.val-ok { color: #3fb950; }
.val-err { color: #f85149; }
button {
    border-radius: 10px;
    min-height: 48px;
    font-size: 15px;
    font-weight: 700;
    border: 1px solid #30363d;
    background-image: none;
    background-color: #21262d;
    color: #e6edf3;
}
button.primary-btn {
    min-height: 58px;
    font-size: 16px;
    background-color: #238636;
    color: #ffffff;
}
button.blue-btn {
    background-color: #1f6feb;
    color: #ffffff;
}
textview, textview text {
    background-color: #090c10;
    color: #9ecbff;
    font-family: monospace;
    font-size: 12px;
}
"""


def build_cmd(args):
    if os.geteuid() == 0:
        return [SCRIPT_PATH] + args
    return ["sudo", "-n", SCRIPT_PATH] + args


def short_sha(sha):
    if not sha:
        return "-"
    return sha[:16] + "..." if len(sha) > 16 else sha


def parse_kv(text):
    out = {}
    for line in text.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


class BootSwitchWindow(Gtk.ApplicationWindow):
    def __init__(self, app):
        super().__init__(application=app, title="切换到 Android")
        self.set_default_size(460, 780)
        self.busy = False

        provider = Gtk.CssProvider()
        provider.load_from_data(CSS)
        Gtk.StyleContext.add_provider_for_screen(
            Gdk.Screen.get_default(),
            provider,
            Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION,
        )

        outer = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        outer.set_margin_top(16)
        outer.set_margin_bottom(16)
        outer.set_margin_start(16)
        outer.set_margin_end(16)
        self.add(outer)

        title = Gtk.Label(label="RMX2111 双系统切换")
        title.set_xalign(0)
        title.get_style_context().add_class("title-label")
        outer.pack_start(title, False, False, 0)

        subtitle = Gtk.Label(label="Debian 12 (Phosh)  <->  Android 13 (KVM + Magisk)")
        subtitle.set_xalign(0)
        subtitle.set_line_wrap(True)
        subtitle.get_style_context().add_class("subtitle-label")
        outer.pack_start(subtitle, False, False, 0)

        self.badge = Gtk.Label(label="正在检测 boot 分区状态...")
        self.badge.set_line_wrap(True)
        self.badge.get_style_context().add_class("badge")
        outer.pack_start(self.badge, False, False, 0)

        card = Gtk.Grid(column_spacing=12, row_spacing=8)
        card.get_style_context().add_class("info-card")
        outer.pack_start(card, False, False, 0)

        self.val_dev = self._add_row(card, 0, "Boot 分区")
        self.val_sha = self._add_row(card, 1, "当前 Boot SHA256")
        self.val_and = self._add_row(card, 2, "Android 镜像")
        self.val_lin = self._add_row(card, 3, "Linux 备份镜像")

        self.btn_android = Gtk.Button(label="重启切换到 Android 13")
        self.btn_android.get_style_context().add_class("primary-btn")
        self.btn_android.connect("clicked", self.on_switch_android)
        outer.pack_start(self.btn_android, False, False, 2)

        row1 = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        row1.set_homogeneous(True)
        outer.pack_start(row1, False, False, 0)

        self.btn_refresh = Gtk.Button(label="刷新与校验")
        self.btn_refresh.get_style_context().add_class("blue-btn")
        self.btn_refresh.connect("clicked", lambda _b: self.refresh_status())
        row1.pack_start(self.btn_refresh, True, True, 0)

        self.btn_flash_only = Gtk.Button(label="仅刷写不重启")
        self.btn_flash_only.connect("clicked", self.on_flash_only)
        row1.pack_start(self.btn_flash_only, True, True, 0)

        self.btn_restore_linux = Gtk.Button(label="撤销并写回 Linux Boot（不重启）")
        self.btn_restore_linux.connect("clicked", self.on_restore_linux)
        outer.pack_start(self.btn_restore_linux, False, False, 0)

        log_hdr = Gtk.Label(label="执行日志")
        log_hdr.set_xalign(0)
        log_hdr.get_style_context().add_class("subtitle-label")
        outer.pack_start(log_hdr, False, False, 0)

        scroller = Gtk.ScrolledWindow()
        scroller.set_vexpand(True)
        scroller.set_min_content_height(180)
        self.log_buf = Gtk.TextBuffer()
        self.log_view = Gtk.TextView(buffer=self.log_buf)
        self.log_view.set_editable(False)
        self.log_view.set_cursor_visible(False)
        self.log_view.set_wrap_mode(Gtk.WrapMode.WORD_CHAR)
        scroller.add(self.log_view)
        outer.pack_start(scroller, True, True, 0)

        self.all_buttons = [
            self.btn_android,
            self.btn_refresh,
            self.btn_flash_only,
            self.btn_restore_linux,
        ]
        self.show_all()
        self.refresh_status()

    def _add_row(self, grid, row, key):
        k = Gtk.Label(label=key)
        k.set_xalign(0)
        k.get_style_context().add_class("info-key")
        v = Gtk.Label(label="检查中...")
        v.set_xalign(0)
        v.set_hexpand(True)
        v.set_selectable(True)
        v.get_style_context().add_class("info-val")
        grid.attach(k, 0, row, 1, 1)
        grid.attach(v, 1, row, 1, 1)
        return v

    def append_log(self, line):
        def _do():
            end = self.log_buf.get_end_iter()
            self.log_buf.insert(end, line + "\n")
            mark = self.log_buf.create_mark(None, self.log_buf.get_end_iter(), False)
            self.log_view.scroll_to_mark(mark, 0.0, False, 0.0, 0.0)
            return False
        GLib.idle_add(_do)

    def set_busy(self, is_busy):
        self.busy = is_busy
        def _do():
            for b in self.all_buttons:
                b.set_sensitive(not is_busy)
            return False
        GLib.idle_add(_do)

    def set_badge(self, text, cls):
        ctx = self.badge.get_style_context()
        for c in ("badge-linux", "badge-android", "badge-warn", "badge-err"):
            ctx.remove_class(c)
        if cls:
            ctx.add_class(cls)
        self.badge.set_text(text)

    def set_val_status(self, widget, status):
        ctx = widget.get_style_context()
        ctx.remove_class("val-ok")
        ctx.remove_class("val-err")
        if status == "ok":
            widget.set_text("SHA256 校验通过")
            ctx.add_class("val-ok")
        elif status == "missing":
            widget.set_text("未部署 (missing)")
            ctx.add_class("val-err")
        else:
            widget.set_text(f"校验异常 ({status})")
            ctx.add_class("val-err")

    def refresh_status(self):
        if self.busy:
            return
        self.set_busy(True)
        self.append_log("$ boot-switch status --kv")

        def worker():
            try:
                proc = subprocess.run(
                    build_cmd(["status", "--kv"]),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
                rc, out = proc.returncode, proc.stdout
            except Exception as exc:
                rc, out = -1, f"Exception: {exc}"

            def apply_ui():
                kv = parse_kv(out)
                if rc != 0 or not kv:
                    self.set_badge("检测失败：请检查 /opt/boot-switch 与 sudoers 配置", "badge-err")
                    self.append_log(out.strip())
                else:
                    cur = kv.get("CURRENT_BOOT", "custom")
                    dev = kv.get("BOOT_DEV", "?")
                    sha = kv.get("CURRENT_SHA256", "")
                    and_st = kv.get("ANDROID_IMG_STATUS", "missing")
                    lin_st = kv.get("LINUX_IMG_STATUS", "missing")

                    self.val_dev.set_text(f"{dev} (32 MiB)")
                    self.val_sha.set_text(short_sha(sha))
                    self.set_val_status(self.val_and, and_st)
                    self.set_val_status(self.val_lin, lin_st)

                    if cur == "linux":
                        self.set_badge("当前 Boot 分区: Debian Linux（就绪，可切回 Android）", "badge-linux")
                    elif cur == "android":
                        self.set_badge("当前 Boot 分区已写入 Android 13（重启即进 Android）", "badge-android")
                    else:
                        self.set_badge("当前 Boot 分区: 自定义内核", "badge-warn")
                    self.append_log(f"[ok] current_boot={cur} android_img={and_st} linux_img={lin_st}")
                self.set_busy(False)
                return False

            GLib.idle_add(apply_ui)

        threading.Thread(target=worker, daemon=True).start()

    def confirm_and_run(self, title, message, args, refresh_after=False):
        if self.busy:
            return
        dlg = Gtk.MessageDialog(
            transient_for=self,
            flags=Gtk.DialogFlags.MODAL,
            message_type=Gtk.MessageType.QUESTION,
            buttons=Gtk.ButtonsType.CANCEL,
            text=title,
        )
        dlg.format_secondary_text(message)
        dlg.add_button("确定执行", Gtk.ResponseType.OK)
        resp = dlg.run()
        dlg.destroy()
        if resp == Gtk.ResponseType.OK:
            self.run_action(args, refresh_after=refresh_after)

    def run_action(self, args, refresh_after=False):
        if self.busy:
            return
        self.set_busy(True)
        self.append_log("\n$ boot-switch " + " ".join(args))

        def worker():
            rc = -1
            try:
                proc = subprocess.Popen(
                    build_cmd(args),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    bufsize=1,
                )
                assert proc.stdout is not None
                for line in proc.stdout:
                    self.append_log(line.rstrip("\n"))
                rc = proc.wait()
            except Exception as exc:
                self.append_log(f"Exception: {exc}")

            def done():
                self.append_log(f"==> exitCode={rc}")
                self.set_busy(False)
                if rc == 0 and refresh_after:
                    self.refresh_status()
                elif rc != 0:
                    err_dlg = Gtk.MessageDialog(
                        transient_for=self,
                        flags=Gtk.DialogFlags.MODAL,
                        message_type=Gtk.MessageType.ERROR,
                        buttons=Gtk.ButtonsType.OK,
                        text="操作失败（未重启）",
                    )
                    err_dlg.format_secondary_text(
                        f"退出码: {rc}\n系统未重启，请查看下方日志排查。"
                    )
                    err_dlg.run()
                    err_dlg.destroy()
                return False

            GLib.idle_add(done)

        threading.Thread(target=worker, daemon=True).start()

    def on_switch_android(self, _btn):
        self.confirm_and_run(
            "切换到 Android 13",
            "即将校验并写入 32 MiB Android Boot 镜像到 boot 分区，回读 SHA256 校验通过后自动同步磁盘并重启回 Android。\n\n确定继续吗？",
            ["to-android"],
            refresh_after=False,
        )

    def on_flash_only(self, _btn):
        self.confirm_and_run(
            "仅刷写 Android Boot（不重启）",
            "将 boot_android.img 写入 boot 分区并回读校验，但不自动重启，方便测试后再决定是否重启。",
            ["to-android", "--no-reboot"],
            refresh_after=True,
        )

    def on_restore_linux(self, _btn):
        self.confirm_and_run(
            "写回 Linux Boot（不重启）",
            "将 /opt/boot-switch/boot_linux.img 写回 boot 分区并回读校验，不自动重启。",
            ["to-linux", "--no-reboot"],
            refresh_after=True,
        )


class BootSwitchApp(Gtk.Application):
    def __init__(self):
        super().__init__(application_id="dev.rmx2111.BootSwitch")

    def do_activate(self):
        win = self.props.active_window
        if not win:
            win = BootSwitchWindow(self)
        win.present()


if __name__ == "__main__":
    app = BootSwitchApp()
    sys.exit(app.run(sys.argv))
