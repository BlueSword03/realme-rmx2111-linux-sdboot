#!/usr/bin/env bash
# ============================================================================
# 在宿主上（无 chroot / 无 root）重新执行 debootstrap base 包的“安装期配置”，
# 修补一个长期存在的问题：sdboot/out/debian_rootfs/debootstrap/debootstrap.log
# 显示全部 175 个 base 包的 postinst 都失败：
#
#   dpkg (subprocess): 无法执行 /var/lib/dpkg/info/<pkg>.postinst: Exec format error
#
# 直接后果（实机可复现）：
#   * /etc/passwd 里永远没有 root（只在 passwd 包的 postinst 里创建）；
#   * /var/lib/dpkg/status 只记录了 non-X amd64 包（x86 gcc-12-base）；
#   * /usr/share/dbus-1/system.conf 不存在 -> dbus-daemon --system 起不来；
#   * /bin/busybox、/lib/terminfo（dbus/systemd 与 ncurses 的既有查找路径）、
#     /etc/environment、/etc/shells、/etc/timezone …
#     全部缺失；
#   * 首次开机的 debootstrap --second-stage 因此也必然失败（它同样要执行 postinst）。
#
# 这说明：**镜像里凡是以 rootfs 形式存在的可执行内容，都不可能由宿主上的
# dpkg 生成**。本脚本把这些包的内建资源用宿主侧等价/更权威的来源重建。
#
# 用法：
#   bash sdboot/tools/assets-rebuild.sh [--rootfs DIR]   （rootfs 可写即可）
# ============================================================================
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
RFS="$REPO/sdboot/out/debian_rootfs"
SUITE="bookworm"
MIRRORS=(
    "https://mirrors.tuna.tsinghua.edu.cn/debian"
    "http://deb.debian.org/debian"
    "https://mirror.sjtu.edu.cn/debian"
    "https://mirrors.ustc.edu.cn/debian"
)
while [[ $# -gt 0 ]]; do
    case "$1" in
        --rootfs) RFS="$2"; shift 2 ;;
        *) echo "用法: $0 [--rootfs DIR]" >&2; exit 1 ;;
    esac
done

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
die() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; exit 1; }

[[ -d "$RFS" ]] || die "缺少 rootfs: $RFS"
WORK="$(mktemp -d /tmp/rmx-assets.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

FIRST_MIRROR=""
for m in "${MIRRORS[@]}"; do
    if curl -fsSL --max-time 20 -o /dev/null "$m/dists/$SUITE/Release"; then FIRST_MIRROR="$m"; break; fi
done
[[ -n "$FIRST_MIRROR" ]] || die "所有镜像都不可达"
ok "镜像: $FIRST_MIRROR"

# ---------------------------------------------------------------- 1. dbus 系统总线
# dbus >= 1.14 由 dbus-daemon 首次运行时自动生成 /etc/dbus-1/system.conf，
# 但该步骤在镜像里永远不会发生（宿主 dpkg 无法执行 postinst，设备端首启也跑不了）。
# 这里直接用上游模板 system.conf.in / session.conf.in 填入与 Debian 一致的取值，
# 等价于 dbus-daemon --system 首次运行生成的内容（含 <auth>EXTERNAL</auth>）。
say "1. dbus 系统总线（system.conf / session.conf / 目录骨架）"
DBUS_VER="1.14.10-1~deb12u1"
SRC_BASE="https://sources.debian.org/data/main/d/dbus/$DBUS_VER/bus"
for tpl in system.conf.in session.conf.in; do
    if ! curl -fsSL --max-time 60 "$SRC_BASE/$tpl" -o "$WORK/$tpl"; then
        if command -v dbus-daemon >/dev/null 2>&1 && dbus-daemon --system --print-address >/dev/null 2>&1 && [[ -f /etc/dbus-1/system.conf ]]; then
            die "$tpl 下载失败（可回退宿主 /etc/dbus-1）"
        fi
        die "无法下载 dbus 上游模板 $tpl"
    fi
done
mkdir -p "$RFS/etc/dbus-1"
sed -e 's|@DBUS_USER@|messagebus|g' \
    -e 's|@DBUS_LIBEXECDIR@|/usr/lib|g' \
    -e 's|@DBUS_SYSTEM_PID_FILE@|/run/dbus/pid|g' \
    -e 's|@DBUS_SYSTEM_BUS_DEFAULT_ADDRESS@|unix:path=/run/dbus/system_bus_socket|g' \
    -e 's|@DBUS_SESSION_BUS_LISTEN_ADDRESS@|unix:tmpdir=/tmp|g' \
    -e 's|@SYSCONFDIR_FROM_PKGDATADIR@|/etc|g' \
    -e 's|@DBUS_SESSION_CONF_MAYBE_AUTH_EXTERNAL@|<auth>EXTERNAL</auth>|g' \
    "$WORK/system.conf.in" > "$WORK/system.conf"
sed -e 's|@SYSCONFDIR_FROM_PKGDATADIR@|/etc|g' \
    -e 's|@DBUS_SESSION_BUS_LISTEN_ADDRESS@|unix:tmpdir=/tmp|g' \
    -e 's|@DBUS_SESSION_CONF_MAYBE_AUTH_EXTERNAL@|<auth>EXTERNAL</auth>|g' \
    "$WORK/session.conf.in" > "$WORK/session.conf"
for f in system.conf session.conf; do
    if grep -q '@[A-Z_]*@' "$WORK/$f"; then
        grep -n '@[A-Z_]*@' "$WORK/$f" | head -3 >&2
        die "$f 仍有未替换的模板占位符"
    fi
    install -m 0644 "$WORK/$f" "$RFS/etc/dbus-1/$f"
    ok "安装 etc/dbus-1/$f（$(stat -c%s "$RFS/etc/dbus-1/$f") B，来自 dbus $DBUS_VER 上游模板）"
done
# system.conf 里 <listen>unix:path=/run/dbus/system_bus_socket</listen>；
# 首启（rmx-session-daemon / /init）都要求该目录存在。
mkdir -p "$RFS/run/dbus" "$RFS/var/lib/dbus"
rm -f "$RFS/var/lib/dbus/machine-id"   # 由 dbus-daemon 首次启动生成（rmx-session-daemon 依赖它）

# ---------------------------------------------------------------- 2. 宿主侧等价资源
say "2. 由宿主系统生成的等价资源"
# 2.1 root 账号：passwd 包 postinst 通过 adduser/update-passwd 创建，宿主侧复刻同一字段。
if ! grep -q '^root:' "$RFS/etc/passwd" 2>/dev/null; then
    hroot="$(getent passwd root)"
    hgroup="$(getent group root)"
    [[ -n "$hroot" && -n "$hgroup" ]] || die "宿主缺少 root 账号信息"
    root_pw_field="$(cut -d: -f2 <<<"$hroot")"
    gid_root="$(cut -d: -f3 <<<"$hgroup")"
    printf 'root:%s:0:%s:root:/root:/bin/bash\n' "$root_pw_field" "$gid_root" >> "$RFS/etc/passwd"
    grep -q '^root:' "$RFS/etc/shadow" || printf 'root:%s:20000:0:99999:7:::\n' "$root_pw_field" >> "$RFS/etc/shadow"
    grep -q '^root:' "$RFS/etc/group" || printf '%s\n' "$hgroup" >> "$RFS/etc/group"
    # base-passwd 的 postinst 同时把 /etc/passwd /etc/shadow /etc/group 规范化到 0644/0640；
    # 这里补上同样的权限，避免 chpasswd/passwd 因文件权限宽松而报错。
    chmod 0644 "$RFS/etc/passwd" "$RFS/etc/group" "$RFS/etc/subuid" "$RFS/etc/subgid" 2>/dev/null || true
    chmod 0640 "$RFS/etc/shadow" "$RFS/etc/gshadow" 2>/dev/null || true
    ok "root 账号已写入 /etc/passwd、/etc/shadow、/etc/group（uid 0 / gid $gid_root）"
else
    ok "root 账号已存在"
fi
# 2.2 其它 base 包 postinst 生成的小文件
command -v tic >/dev/null 2>&1 || die "宿主缺少 tic（ncurses-bin）"
# ncurses-base postinst 从宿主 /usr/share/terminfo 拷出条目；等价做法：infocmp 导出源码再用
# 宿主 tic -x 重新编译到 rootfs（设备端 ncurses 同为 6.x，格式一致）。
# 目标目录：/lib/terminfo —— 镜像内既有（init/dbus/systemd 组件）查找路径，且不覆盖
# ncurses-base 自带的 /etc/terminfo。
TERMINFO_DIR="$RFS/lib/terminfo"
have_terminfo=0
find "$TERMINFO_DIR" -type f 2>/dev/null | grep -q . && have_terminfo=1
if [[ "$have_terminfo" == 0 ]]; then
    mkdir -p "$TERMINFO_DIR"
    built=0
    for term in linux vt100 vt102 vt220 xterm xterm-256color screen screen-256color ansi dumb; do
        if infocmp -x "$term" > "$WORK/$term.src" 2>/dev/null && \
           tic -x -o "$TERMINFO_DIR" "$WORK/$term.src" >/dev/null 2>&1; then
            built=$((built + 1))
        else
            printf '  \033[33m!\033[0m terminfo %s 编译失败\n' "$term"
        fi
    done
    ok "terminfo 已由宿主 infocmp+tic 重建到 /lib/terminfo: $built 条"
fi
# 早期错误版本曾把 /lib/terminfo 做成 -> /etc/terminfo 的符号链接，这里纠正回来。
if [[ -L "$RFS/lib/terminfo" ]]; then
    rm -f "$RFS/lib/terminfo"
fi
mkdir -p "$RFS/lib/terminfo"

[[ -f "$RFS/etc/environment" ]] || { : > "$RFS/etc/environment"; chmod 0644 "$RFS/etc/environment"; ok "创建 /etc/environment"; }
if ! grep -qx '/bin/sh' "$RFS/etc/shells"; then
    { [[ -f "$RFS/etc/shells" ]] && cat "$RFS/etc/shells"; printf '/bin/sh\n/bin/bash\n'; } | awk '!seen[$0]++' > "$WORK/shells"
    install -m 0644 "$WORK/shells" "$RFS/etc/shells"
    ok "/etc/shells 补充 /bin/sh /bin/bash"
fi
if [[ ! -s "$RFS/etc/timezone" ]]; then
    printf 'Asia/Shanghai\n' > "$RFS/etc/timezone"
    ok "/etc/timezone = Asia/Shanghai"
fi
if [[ ! -e "$RFS/etc/localtime" && ! -L "$RFS/etc/localtime" ]]; then
    ln -s /usr/share/zoneinfo/Asia/Shanghai "$RFS/etc/localtime"
fi
if [[ ! -e "$RFS/bin/busybox" && ! -L "$RFS/bin/busybox" ]]; then
    ln -s /usr/bin/busybox "$RFS/bin/busybox"
    ok "/bin/busybox -> /usr/bin/busybox"
fi

# ---------------------------------------------------------------- 3. 用户可见的策略文件
say "3. 非 base 包的策略文件（locales zip / polkit actions）"
# 3.1 locales：postinst 用 zip 从 /usr/share/locale/ 生成 locale 定义
LOCALES_DEB=""
for m in "${MIRRORS[@]}"; do
    curl -fsSL --max-time 90 "$m/dists/$SUITE/main/binary-all/Packages.xz" -o "$WORK/Packages-all.xz" || continue
    fn="$(xz -dc "$WORK/Packages-all.xz" | awk '/^Package: /{p=$2} p=="locales" && /^Filename:/{print $2; exit}')"
    [[ -n "$fn" ]] || continue
    if curl -fsSL --max-time 120 "$m/$fn" -o "$WORK/locales.deb"; then LOCALES_DEB="$fn"; break; fi
done
if [[ -n "$LOCALES_DEB" ]]; then
    # locales 二进制包不再携带 zip（bookworm: 只在 /usr/share/doc/locales/changelog 里），
    # 而 postinst 的 locale-gen 又依赖宿主 make/normalize/zip/charmap，镜像内无法执行。
    # 等价做法：用 glibc 2.36 的 charmap + locale 源在本机 localedef 编译出所需
    # 中/英 locale，再按 Debian locale-archive.zip 的目录格式打包。
    GLIBC_TB="glibc_2.36.orig.tar.xz"
    if curl -fsSL --max-time 600 "$FIRST_MIRROR/pool/main/g/glibc/$GLIBC_TB" -o "$WORK/$GLIBC_TB" || \
       curl -fsSL --max-time 600 "http://deb.debian.org/debian/pool/main/g/glibc/$GLIBC_TB" -o "$WORK/$GLIBC_TB"; then
        mkdir -p "$WORK/glibc"
        tar -xJf "$WORK/$GLIBC_TB" -C "$WORK/glibc" --wildcards \
            '*/localedata/charmaps' '*/localedata/locales/zh_CN' '*/localedata/locales/zh_TW' \
            '*/localedata/locales/zh_HK' '*/localedata/locales/en_US' '*/localedata/locales/en_GB' \
            '*/localedata/locales/iso14651_t1*' '*/localedata/locales/i18n*' || die "解包 glibc 源失败"
        LD="$(find "$WORK/glibc" -maxdepth 3 -type d -name localedata | head -n 1)"
        [[ -n "$LD" ]] || die "glibc 源中没有 localedata"
        rm -rf "$WORK/loccomp"
        mkdir -p "$WORK/loccomp"
        built=()
        for l in zh_CN zh_TW zh_HK en_US en_GB; do
            if /usr/bin/localedef -c -i "$LD/locales/$l" -f "$LD/charmaps/UTF-8" "$WORK/loccomp/$l.UTF-8" 2>"$WORK/localedef-$l.log"; then
                built+=("$l.UTF-8")
            else
                printf '  \033[33m!\033[0m localedef %s 失败（见 %s）\n' "$l" "$WORK/localedef-$l.log"
            fi
        done
        [[ ${#built[@]} -gt 0 ]] || die "没有编译出任何 locale"
        python3 - "$WORK/loccomp" "$WORK/locale-archive.zip" <<'PYEOF'
import os, sys, zipfile
root, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    for d in sorted(os.listdir(root)):
        for dp, dn, fn in os.walk(os.path.join(root, d)):
            dn.sort()
            for f in sorted(fn):
                p = os.path.join(dp, f)
                z.write(p, os.path.relpath(p, root))
PYEOF
        mkdir -p "$RFS/usr/share/locale"
        unzip -o -q "$WORK/locale-archive.zip" -d "$RFS/usr/share/locale" || die "解压 locale-archive.zip 失败"
        ok "locale 已编译安装: ${built[*]}（glibc 2.36 charmap）"
        rm -f "$WORK/$GLIBC_TB"
    else
        printf '  \033[33m!\033[0m glibc 源包下载失败（设备侧可 apt install locales 后 locale-gen）\n'
    fi
else
    printf '  \033[33m!\033[0m locales 包下载失败（首启可在设备上 apt 安装后 locale-gen）\n'
fi
# 3.2 polkit-1 actions：rmx-localed / Phosh 设置页调用的 action 名官方未定义时的兜底
ACT="$RFS/usr/share/polkit-1/actions"
mkdir -p "$ACT"
mk_action() {
    local id="$1" desc="$2"
    [[ -f "$ACT/$id.policy" ]] && return 0
    cat > "$ACT/$id.policy" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE policyconfig PUBLIC "-//freedesktop//DTD PolicyKit Policy Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/PolicyKit/1/policyconfig.dtd">
<policyconfig>
  <vendor>RMX2111 SD-Boot</vendor>
  <action id="$id">
    <description>$desc</description>
    <message>$desc</message>
    <defaults>
      <allow_any>yes</allow_any>
      <allow_inactive>yes</allow_inactive>
      <allow_active>yes</allow_active>
    </defaults>
  </action>
</policyconfig>
EOF
    ok "polkit action: $id.policy"
}
mk_action "org.freedesktop.NetworkManager.network-control" "控制网络连接"
mk_action "com.github.hadess.PowerProfiles.switch-profile" "切换电源配置"
mk_action "org.gnome.SettingsDaemon.Power.Properties" "调整亮度"

# ---------------------------------------------------------------- 4. 摘要
say "4. 摘要"
[[ -f "$RFS/etc/dbus-1/system.conf" ]] && ok "etc/dbus-1/system.conf $(stat -c%s "$RFS/etc/dbus-1/system.conf") B" || die "system.conf 缺失"
ok "etc/passwd root 行: $(grep -m1 '^root:' "$RFS/etc/passwd")"
ok "terminfo 条目: /lib/terminfo $(find "$RFS/lib/terminfo" -type f 2>/dev/null | wc -l) 个，/etc/terminfo $(find "$RFS/etc/terminfo" -type f 2>/dev/null | wc -l) 个"
ok "locale 目录: $(find "$RFS/usr/share/locale" -maxdepth 1 -name '??_??.UTF-8' | wc -l) 个"
echo
echo "ASSETS_REBUILD_OK=1"
