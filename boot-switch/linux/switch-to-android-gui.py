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

CSS = """
/* GTK3 + cairo 软件渲染下，带 background-color 的控件会把自己画成独立图层：
 * 状态更新时只做局部重绘，GTK 用旧图层"打补丁"，文字边缘就会叠出彩边/双影。
 * 这里把彩色底块改用 inset box-shadow 绘制（在控件自身的绘制阶段直接画在窗口上，
 * 不产生额外图层），并按需对按钮开 flat / relief=none，彻底绕开该缺陷。
 */
window, headerbar {
    background-color: #0d1117;
    color: #e6edf3;
}
headerbar {
    background-image: none;
    border: none;
    box-shadow: none;
    min-height: 0;
    padding: 0;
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
/* 徽章：用 inset box-shadow 做圆角底色，文字直接画在同一次绘制里 */
.badge {
    font-size: 14px;
    font-weight: 700;
    color: #ffffff;
    background-color: transparent;
    background-image: none;
    border: none;
    box-shadow: inset 0 0 0 9999px #21262d;
    padding: 10px 14px;
}
.badge-linux { box-shadow: inset 0 0 0 9999px #1f6feb; }
.badge-android { box-shadow: inset 0 0 0 9999px #238636; }
.badge-warn { box-shadow: inset 0 0 0 9999px #9e6a03; }
.badge-err { box-shadow: inset 0 0 0 9999px #da3633; }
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
/* 按钮：不用背景色，靠 inset box-shadow 出胶囊底色；文字与底色同一次绘制 */
button {
    border: none;
    min-height: 48px;
    font-size: 15px;
    font-weight: 700;
    background-image: none;
    background-color: transparent;
    color: #e6edf3;
    border-radius: 10px;
    box-shadow: inset 0 0 0 9999px #21262d;
    padding: 8px 16px;
}
button.primary-btn {
    min-height: 58px;
    font-size: 16px;
    color: #ffffff;
    box-shadow: inset 0 0 0 9999px #238636;
}
button.blue-btn {
    color: #ffffff;
    box-shadow: inset 0 0 0 9999px #1f6feb;
}
/* GTK3 会把按钮的 :focus/:hover/:active/:checked 当作不同绘制状态：
 * 只要有一个状态没被显式覆盖，GTK 就回落到原生绘制 —— 那正是"点一次重影、
 * 再点另一个才恢复"的原因（焦点在按钮间转移时才触发整块重绘）。
 * 这里把所有状态都钉死到同一条 inset box-shadow 路径，并关掉 outline。
 */
button,
button:hover,
button:active,
button:checked,
button:focus,
button:focus:hover,
button:focus:active,
button:backdrop,
button.flat,
button.flat:hover,
button.flat:active,
button.flat:focus,
button.text-button,
button.text-button:hover,
button.text-button:active,
button.text-button:focus {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #21262d;
    color: #e6edf3;
    outline: none;
    -gtk-outline-radius: 0;
}
button.primary-btn,
button.primary-btn:hover,
button.primary-btn:active,
button.primary-btn:checked,
button.primary-btn:focus,
button.primary-btn:focus:hover,
button.primary-btn:backdrop {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #238636;
    color: #ffffff;
    outline: none;
}
button.blue-btn,
button.blue-btn:hover,
button.blue-btn:active,
button.blue-btn:checked,
button.blue-btn:focus,
button.blue-btn:focus:hover,
button.blue-btn:backdrop {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #1f6feb;
    color: #ffffff;
    outline: none;
}
/* .busy：忙碌态外观（替代 set_sensitive，避免 insensitive 的绘制缺陷） */
button.busy,
button.busy:hover,
button.busy:active,
button.busy:focus,
button.primary-btn.busy,
button.primary-btn.busy:hover,
button.blue-btn.busy,
button.blue-btn.busy:hover {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #1c2128;
    color: #6e7681;
    outline: none;
}
button.primary-btn.busy,
button.primary-btn.busy:hover {
    box-shadow: inset 0 0 0 9999px #1b4d2a;
}
button.blue-btn.busy,
button.blue-btn.busy:hover {
    box-shadow: inset 0 0 0 9999px #163a6b;
}
/* 忙碌时按钮会被 set_sensitive(False)，进入 :disabled 状态。
 * GTK 对 disabled 走的是另一条绘制路径（原生灰化 + 抠图），
 * 不覆盖就会出现"点一下变灰再恢复后文字重影"，直到焦点/状态再次变化才刷新。
 * 这里把 disabled 也钉到 inset 绘制，用变暗的颜色表达不可用。
 */
button:disabled,
button:disabled:hover,
button:disabled:focus,
button.flat:disabled {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #161b22;
    color: #6e7681;
    outline: none;
}
button.primary-btn:disabled,
button.primary-btn:disabled:hover,
button.primary-btn:disabled:focus {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #1b4d2a;
    color: #8b949e;
}
button.blue-btn:disabled,
button.blue-btn:disabled:hover,
button.blue-btn:disabled:focus {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #163a6b;
    color: #8b949e;
}
/* 对话框：MessageDialog 走系统主题，统一切到深色并复用同一套 inset 绘制 */
dialog,
messagedialog,
dialog .titlebar,
messagedialog .titlebar,
.toolbar {
    background-color: #161b22;
    background-image: none;
    color: #e6edf3;
    border: none;
    box-shadow: none;
}
dialog label,
messagedialog label {
    color: #e6edf3;
}
dialog button,
messagedialog button,
dialog button:hover,
messagedialog button:hover,
dialog button:active,
messagedialog button:active,
dialog button:focus,
messagedialog button:focus,
dialog button.default,
messagedialog button.default,
dialog button.default:hover,
messagedialog button.default:hover,
dialog button.default:active,
messagedialog button.default:active,
dialog button.default:focus,
messagedialog button.default:focus,
dialog button.suggested-action,
messagedialog button.suggested-action,
dialog button.suggested-action:hover,
messagedialog button.suggested-action:hover,
dialog button.suggested-action:active,
messagedialog button.suggested-action:active,
dialog button.suggested-action:focus,
messagedialog button.suggested-action:focus {
    background-image: none;
    background-color: transparent;
    border: none;
    box-shadow: inset 0 0 0 9999px #21262d;
    color: #e6edf3;
    border-radius: 8px;
    padding: 6px 14px;
    outline: none;
    -gtk-outline-radius: 0;
}
/* 主操作（确定执行 / OK）统一用蓝色强调，含默认态与焦点态 */
dialog button.default,
messagedialog button.default,
dialog button.default:hover,
messagedialog button.default:hover,
dialog button.default:active,
messagedialog button.default:active,
dialog button.default:focus,
messagedialog button.default:focus,
dialog button.suggested-action,
messagedialog button.suggested-action,
dialog button.suggested-action:hover,
messagedialog button.suggested-action:hover,
dialog button.suggested-action:active,
messagedialog button.suggested-action:active,
dialog button.suggested-action:focus,
messagedialog button.suggested-action:focus {
    box-shadow: inset 0 0 0 9999px #1f6feb;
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
        super().__init__(application=app, title="切换系统")
        self.set_default_size(460, 780)
        self.busy = False

        provider = Gtk.CssProvider()
        provider.load_from_data(CSS.encode("utf-8"))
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

        # 按钮关闭 GTK 原生 relief/阴影与焦点环：
        # 焦点环会让按钮自己被画进一个额外图层，局部重绘时就成了"重影"的来源。
        for b in (self.btn_android, self.btn_refresh, self.btn_flash_only, self.btn_restore_linux):
            b.set_relief(Gtk.ReliefStyle.NONE)
            b.set_focus_on_click(False)
            b.set_can_focus(False)
            b.get_style_context().add_class("flat")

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
        """忙碌态：只拦截点击并改外观，绝不动 set_sensitive。

        原先用 set_sensitive(False) 来禁用按钮，会踩到 GTK3 的一个坑：
        按钮进入 insensitive 后会走独立的绘制/缓存路径，恢复 sensitive 时
        并不保证整块重绘 —— 表现就是"点一次刷新后两个按钮文字都重影，
        要多点几次强行刷新才恢复"。这里改成：
          - 逻辑上忽略点击（self.busy 判断已在各入口处做）
          - 外观上只加一个 .busy 类，颜色走同一条 inset box-shadow 路径
        """
        self.busy = is_busy
        def _do():
            for b in self.all_buttons:
                ctx = b.get_style_context()
                if is_busy:
                    ctx.add_class("busy")
                else:
                    ctx.remove_class("busy")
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

    def _make_dialog(self, msg_type, buttons, text):
        """统一构造对话框，并把它纳入应用的深色样式。

        Gtk.MessageDialog 默认读系统主题（浅色）且按钮带背景色 —— 既与界面割裂，
        也会复现"按钮文字重影"。这里显式设置背景色、给整个对话框打上样式类，
        底下 CSS 的 `dialog/messagedialog` 规则即可生效。
        """
        dlg = Gtk.MessageDialog(
            transient_for=self,
            flags=Gtk.DialogFlags.MODAL,
            message_type=msg_type,
            buttons=buttons,
            text=text,
        )
        dlg.get_style_context().add_class("bootswitch-dialog")
        dlg.override_background_color(Gtk.StateFlags.NORMAL, Gdk.RGBA(0.086, 0.106, 0.137, 1.0))
        for btn in dlg.get_action_area().get_children():
            btn.set_relief(Gtk.ReliefStyle.NONE)
            btn.get_style_context().add_class("flat")
        return dlg

    @staticmethod
    def _set_primary_action(dlg):
        """把「确定执行」设为默认按钮（回车即确认），并标成建议动作。

        MessageDialog 默认把 Cancel 当默认按钮，回车会取消，且默认按钮走 .default
        绘制路径 —— 不显式指定就会出现"确认键反而重影、回车误触取消"。
        """
        for btn in dlg.get_action_area().get_children():
            label = btn.get_child()
            text = label.get_label() if hasattr(label, "get_label") else ""
            if text in ("确定执行", "_OK", "OK") or text.endswith("确定执行"):
                dlg.set_default(btn)
                btn.get_style_context().add_class("suggested-action")
                break

    def confirm_and_run(self, title, message, args, refresh_after=False):
        if self.busy:
            return
        dlg = self._make_dialog(Gtk.MessageType.QUESTION, Gtk.ButtonsType.CANCEL, title)
        dlg.format_secondary_text(message)
        ok_btn = dlg.add_button("确定执行", Gtk.ResponseType.OK)
        # add_button 之后按钮才存在：必须此刻设为默认，否则默认按钮会落在 Cancel 上，
        # 而「确定执行」保持普通按钮状态（.default 那条绘制路径未被覆盖，就会出现重影）
        ok_btn.set_can_default(True)
        dlg.set_default(ok_btn)
        ok_btn.get_style_context().add_class("suggested-action")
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
                    err_dlg = self._make_dialog(
                        Gtk.MessageType.ERROR, Gtk.ButtonsType.OK, "操作失败（未重启）")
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
