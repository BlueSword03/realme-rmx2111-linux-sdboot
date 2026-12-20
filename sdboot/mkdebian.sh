#!/usr/bin/env bash
# ============================================================================
# 构建 RMX2111 SD-Boot Debian 12 (bookworm, arm64) rootfs 镜像
#
# 架构说明（无需 qemu-user-static，无需宿主机 sudo，零 UFS 写入）：
#   1. 宿主机用 fakeroot + debootstrap --arch=arm64 --foreign --variant=minbase
#      下载并解包 Debian 12 bookworm 基础系统 + SSH/Wi-Fi 工具包
#   2. 注入本仓库静态图形栈 (kms-display/panel/statusd/kmsctl/tapd)、
#      静态 wmt-init、16 个 CONSYS/Wi-Fi 固件、wifi-up 以及 Debian /init
#   3. 用 mkfs.ext4 -d（4.14 兼容特性）打包为 4090 MB ext4 镜像 + .gz 压缩包
#   4. 手机首次启动时，/init 在真机 ARM64 上自动运行 debootstrap --second-stage
#      与 /sbin/debian-firstboot，完成后自动拉起 sshd (22) 与触摸面板
#
# 用法:
#   bash sdboot/mkdebian.sh --stage1    仅执行 debootstrap --foreign
#   bash sdboot/mkdebian.sh --overlay   仅更新 RMX2111 图形栈/固件/启动脚本
#   bash sdboot/mkdebian.sh --image     仅重新打包 debian.ext4 (+ .gz)
#   bash sdboot/mkdebian.sh --all       全流程（默认）
# ============================================================================
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDDIR="$REPO/sdboot"
OUT="$SDDIR/out"
RFS="$OUT/debian_rootfs"
FSTATE="$OUT/.debian_fakeroot.state"
IMG="$OUT/debian.ext4"
IMG_GZ="$OUT/debian.ext4.gz"

SUITE="${SUITE:-bookworm}"
MIRROR="${MIRROR:-https://mirrors.tuna.tsinghua.edu.cn/debian}"
SIZE_MB="${SIZE_MB:-4090}"
FAKEROOT="${FAKEROOT:-fakeroot-tcp}"

# Phase 1 基础包：确保串口 busybox、SSH、Wi-Fi、DHCP、网络诊断、dbus、sudo 开箱即用
PKGS=(
    busybox-static
    openssh-server
    wpasupplicant
    iw
    iproute2
    isc-dhcp-client
    psmisc
    ca-certificates
    curl
    wget
    iputils-ping
    net-tools
    dnsutils
    sudo
    nano
    less
    htop
    procps
    locales
    dbus
    kmod
    usbutils
    tzdata
)

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
err() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; }
die() { err "$*"; exit 1; }

check_tools() {
    for t in debootstrap "$FAKEROOT" mkfs.ext4 e2fsck gzip; do
        command -v "$t" >/dev/null 2>&1 || die "缺少宿主机工具: $t"
    done
}

stage1() {
    say "Stage 1: debootstrap --foreign ($SUITE arm64)"
    check_tools

    if [[ -f "$RFS/debootstrap/debootstrap" && -e "$RFS/bin/busybox" && "${FORCE_REBUILD:-0}" != "1" ]]; then
        ok "检测到已有未完成 second-stage 的 $RFS（设置 FORCE_REBUILD=1 可清空重建）"
        return 0
    fi

    mkdir -p "$OUT"
    rm -rf "$RFS" "$FSTATE"
    mkdir -p "$RFS"

    local include_csv
    include_csv="$(IFS=,; echo "${PKGS[*]}")"
    ok "镜像源: $MIRROR"
    ok "预装包 (${#PKGS[@]}): $include_csv"

    "$FAKEROOT" -s "$FSTATE" -- \
        debootstrap --arch=arm64 --foreign --variant=minbase \
        --include="$include_csv" \
        "$SUITE" "$RFS" "$MIRROR" || die "debootstrap --foreign 失败"

    # 预提取 busybox-static 里的 /bin/busybox 到 /usr/bin/busybox（usrmerge 下 /bin -> usr/bin），
    # 确保首次开机在 --second-stage 运行前，init.c 串口 shell 与 /init 的 busybox ip 就能立刻工作。
    local bb_deb
    bb_deb="$(ls "$RFS"/var/cache/apt/archives/busybox-static_*.deb 2>/dev/null | head -n 1)"
    [[ -f "$bb_deb" ]] || die "未找到 busybox-static_*.deb"
    dpkg-deb --fsys-tarfile "$bb_deb" | tar -xOf - ./bin/busybox > "$RFS/usr/bin/busybox" || die "预提取 busybox 失败"
    chmod 0755 "$RFS/usr/bin/busybox"

    [[ -x "$RFS/bin/busybox" ]] || die "rootfs 中缺少可执行 /bin/busybox"
    ok "Stage 1 完成 ($(du -sh "$RFS" | cut -f1))"
}

overlay() {
    say "注入 RMX2111 驱动/固件/静态图形栈/启动脚本"
    [[ -d "$RFS" ]] || die "先运行 $0 --stage1"

    local SRC="$SDDIR/rootfs_src"
    local DSRC="$SDDIR/debian_src"
    local GFX="$REPO/gfx/dist"

    [[ -d "$GFX" ]]  || die "缺少 $GFX（先运行 bash gfx/build.sh）"
    [[ -d "$DSRC" ]] || die "缺少 $DSRC"

    # 若尚未预提取 busybox（例如断点续跑 --overlay），从缓存 deb 中补提取
    if [[ ! -x "$RFS/bin/busybox" ]]; then
        local bb_deb
        bb_deb="$(ls "$RFS"/var/cache/apt/archives/busybox-static_*.deb 2>/dev/null | head -n 1)"
        if [[ -f "$bb_deb" ]]; then
            dpkg-deb --fsys-tarfile "$bb_deb" | tar -xOf - ./bin/busybox > "$RFS/usr/bin/busybox"
            chmod 0755 "$RFS/usr/bin/busybox"
        fi
    fi

    mkdir -p "$RFS/opt/kms" "$RFS/sbin" "$RFS/lib/firmware" \
             "$RFS/usr/share/fonts" "$RFS/root/.ssh" "$RFS/run"

    for b in kms-display panel statusd kmsctl tapd; do
        install -m 0755 "$GFX/$b" "$RFS/opt/kms/$b"
    done
    for t in probe_power probe_wifi; do
        [[ -f "$GFX/$t" ]] && install -m 0755 "$GFX/$t" "$RFS/opt/kms/$t"
    done

    for f in start-gui gui-watchdog wifi-up; do
        [[ -f "$SRC/sbin/$f" ]] && install -m 0755 "$SRC/sbin/$f" "$RFS/sbin/$f"
    done
    [[ -f "$GFX/wmt-init" ]] && install -m 0755 "$GFX/wmt-init" "$RFS/sbin/wmt-init"

    # Debian 专属 /init、firstboot、/sbin 守护进程与 XFCE/Phosh 启停脚本。
    # 直接遍历 debian_src/sbin/，新增守护脚本无需再改本脚本（历史上曾因手工
    # 维护名单漏掉 rmx-localed / rmx-sensor-proxy / rmx-session-restart* 等）。
    install -m 0755 "$DSRC/init" "$RFS/init"
    for src in "$DSRC"/sbin/*; do
        [[ -f "$src" ]] || continue
        install -m 0755 "$src" "$RFS/sbin/$(basename "$src")"
    done
    # 清理历史遗留的字节码缓存（旧版镜像里 /sbin/__pycache__ 会被误拷进去）
    rm -rf "$RFS/sbin/__pycache__" "$RFS/usr/local/share/rmx-gpu/__pycache__"
    ok "debian_src/sbin: $(find "$DSRC/sbin" -maxdepth 1 -type f | wc -l) 个脚本已同步"
    if [[ -x "$RFS/sbin/start-phosh" ]]; then
        mkdir -p "$RFS/usr/local/sbin"
        ln -sf /sbin/start-phosh "$RFS/usr/local/sbin/start-phosh"
    fi
    if [[ -n "${DEFAULT_DISPLAY_MODE:-}" ]]; then
        printf '%s\n' "$DEFAULT_DISPLAY_MODE" > "$RFS/etc/display-mode"
    fi
    # GPU Phase 2: 启动时渲染器配置。gles2 为 opt-in；缺省 pixman 保证任何
    # 情况下桌面都能起来（start-phosh 里还有 gles2 失败自动回退 pixman）。
    if [[ ! -f "$RFS/etc/rmx-gpu-renderer" ]]; then
        printf '%s\n' "${DEFAULT_GPU_RENDERER:-pixman}" > "$RFS/etc/rmx-gpu-renderer"
    fi
    # GPU Phase 1 运行时配置（opt-in，不改变当前 pixman 桌面）：
    #   zink-env.sh（Mesa Zink/malisx2 环境）、ICD/layer manifest 副本、
    #   udev 规则副本，供用户按需安装或手工 source。
    if [[ -d "$DSRC/usr/local/share/rmx-gpu" ]]; then
        mkdir -p "$RFS/usr/local/share/rmx-gpu"
        install -m 0644 "$DSRC/usr/local/share/rmx-gpu/"*.json "$RFS/usr/local/share/rmx-gpu/" 2>/dev/null || true
        install -m 0644 "$DSRC/usr/local/share/rmx-gpu/"*.rules "$RFS/usr/local/share/rmx-gpu/" 2>/dev/null || true
        install -m 0755 "$DSRC/usr/local/share/rmx-gpu/zink-env.sh" "$RFS/usr/local/share/rmx-gpu/zink-env.sh"
    fi
    for rule in 61-rmx2111-touch.rules 70-rmx-gpu.rules 90-rmx-backlight.rules 91-rmx-vibrator.rules 92-rmx-flashlight.rules; do
        if [[ -f "$DSRC/etc/udev/rules.d/$rule" ]]; then
            mkdir -p "$RFS/etc/udev/rules.d"
            install -m 0644 "$DSRC/etc/udev/rules.d/$rule" "$RFS/etc/udev/rules.d/$rule"
        fi
    done
    if [[ -f "$DSRC/etc/elogind/logind.conf.d/10-rmx2111.conf" ]]; then
        mkdir -p "$RFS/etc/elogind/logind.conf.d"
        install -m 0644 "$DSRC/etc/elogind/logind.conf.d/10-rmx2111.conf" "$RFS/etc/elogind/logind.conf.d/10-rmx2111.conf"
    fi
    if [[ -d "$DSRC/lib/elogind/system-sleep" ]]; then
        mkdir -p "$RFS/lib/elogind/system-sleep"
        for f in "$DSRC"/lib/elogind/system-sleep/*; do
            [[ -f "$f" ]] && install -m 0755 "$f" "$RFS/lib/elogind/system-sleep/$(basename "$f")"
        done
    fi
    for rule in 50-rmx-power.rules 50-rmx-network.rules 50-rmx-locale.rules; do
        if [[ -f "$DSRC/etc/polkit-1/rules.d/$rule" ]]; then
            mkdir -p "$RFS/etc/polkit-1/rules.d"
            install -m 0644 "$DSRC/etc/polkit-1/rules.d/$rule" "$RFS/etc/polkit-1/rules.d/$rule"
        fi
    done
    # systemd-localed is absent (no systemd) -> our own locale1 provider.
    if [[ -f "$DSRC/usr/share/polkit-1/actions/org.freedesktop.locale1.policy" ]]; then
        mkdir -p "$RFS/usr/share/polkit-1/actions"
        install -m 0644 "$DSRC/usr/share/polkit-1/actions/org.freedesktop.locale1.policy" \
            "$RFS/usr/share/polkit-1/actions/org.freedesktop.locale1.policy"
    fi
    if [[ -f "$DSRC/etc/NetworkManager/conf.d/10-rmx2111.conf" ]]; then
        mkdir -p "$RFS/etc/NetworkManager/conf.d"
        install -m 0644 "$DSRC/etc/NetworkManager/conf.d/10-rmx2111.conf" "$RFS/etc/NetworkManager/conf.d/10-rmx2111.conf"
    fi
    for dbus_cfg in 99-rmx-bluetooth.conf net.hadess.SensorProxy.conf org.freedesktop.locale1.conf; do
        if [[ -f "$DSRC/etc/dbus-1/system.d/$dbus_cfg" ]]; then
            mkdir -p "$RFS/etc/dbus-1/system.d"
            install -m 0644 "$DSRC/etc/dbus-1/system.d/$dbus_cfg" "$RFS/etc/dbus-1/system.d/$dbus_cfg"
        fi
    done
    if [[ -f "$DSRC/usr/share/dbus-1/system-services/org.freedesktop.locale1.service" ]]; then
        mkdir -p "$RFS/usr/share/dbus-1/system-services"
        install -m 0644 "$DSRC/usr/share/dbus-1/system-services/org.freedesktop.locale1.service" \
            "$RFS/usr/share/dbus-1/system-services/org.freedesktop.locale1.service"
    fi
    # Passwordless restricted sudo rules (session restart, USB mode switch, etc.).
    if [[ -d "$DSRC/etc/sudoers.d" ]]; then
        mkdir -p "$RFS/etc/sudoers.d"
        for f in "$DSRC"/etc/sudoers.d/*; do
            [[ -f "$f" ]] && install -m 0440 "$f" "$RFS/etc/sudoers.d/$(basename "$f")"
        done
    fi
    if [[ -d "$DSRC/usr/local/bin" ]]; then
        mkdir -p "$RFS/usr/local/bin"
        for f in "$DSRC"/usr/local/bin/*; do
            [[ -f "$f" ]] && install -m 0755 "$f" "$RFS/usr/local/bin/$(basename "$f")"
        done
    fi
    if [[ -d "$DSRC/usr/share/icons" ]]; then
        while IFS= read -r -d '' ic; do
            local rel="${ic#"$DSRC"/}"
            mkdir -p "$RFS/$(dirname "$rel")"
            install -m 0644 "$ic" "$RFS/$rel"
        done < <(find "$DSRC/usr/share/icons" -type f -print0)
    fi
    if [[ -f "$DSRC/etc/bluetooth/main.conf" ]]; then
        mkdir -p "$RFS/etc/bluetooth"
        install -m 0644 "$DSRC/etc/bluetooth/main.conf" "$RFS/etc/bluetooth/main.conf"
    fi
    if [[ -d "$DSRC/usr/share/alsa/ucm2/conf.d/mt6853-mt6359" ]]; then
        mkdir -p "$RFS/usr/share/alsa/ucm2/conf.d/mt6853-mt6359"
        install -m 0644 "$DSRC/usr/share/alsa/ucm2/conf.d/mt6853-mt6359/mt6853-mt6359.conf" "$RFS/usr/share/alsa/ucm2/conf.d/mt6853-mt6359/mt6853-mt6359.conf"
        install -m 0644 "$DSRC/usr/share/alsa/ucm2/conf.d/mt6853-mt6359/HiFi.conf" "$RFS/usr/share/alsa/ucm2/conf.d/mt6853-mt6359/HiFi.conf"
    fi
    # .desktop 覆盖：
    #   * rmx-torch.desktop —— 手电筒入口；
    #   * org.sigxcpu.MobileSettings.desktop —— 覆盖上游 desktop 使应用网格
    #     显示中文名（Debian 包未带 zh_CN 翻译）。
    if [[ -d "$DSRC/usr/share/applications" ]]; then
        mkdir -p "$RFS/usr/share/applications"
        for f in "$DSRC"/usr/share/applications/*.desktop; do
            [[ -f "$f" ]] && install -m 0644 "$f" "$RFS/usr/share/applications/$(basename "$f")"
        done
    fi
    [[ -f "$REPO/gfx/x11-kms-bridge.c" ]] && install -m 0644 "$REPO/gfx/x11-kms-bridge.c" "$RFS/opt/kms/x11-kms-bridge.c"

    # CONSYS/WMT + gen4m Wi-Fi 固件
    for fw in "$REPO"/gfx/firmware/WIFI_RAM_CODE_* "$REPO"/gfx/firmware/soc2_0_*_hdr.bin "$REPO"/gfx/firmware/mt6631_fm_*.bin "$REPO"/gfx/firmware/*.cfg; do
        [[ -f "$fw" ]] || continue
        install -m 0644 "$fw" "$RFS/lib/firmware/$(basename "$fw")"
    done

    # TTF 字体
    if [[ -f "$REPO/gfx/fonts/DejaVuSans.ttf" ]]; then
        install -m 0644 "$REPO/gfx/fonts/DejaVuSans.ttf" "$RFS/usr/share/fonts/DejaVuSans.ttf"
    fi
    if [[ -f "$REPO/gfx/fonts/DejaVuSans-Bold.ttf" ]]; then
        install -m 0644 "$REPO/gfx/fonts/DejaVuSans-Bold.ttf" "$RFS/usr/share/fonts/DejaVuSans-Bold.ttf"
    fi

    # 中文翻译补齐：
    #   * Debian bookworm 的 phosh 包只在 zh_Hans_CN 下带 phosh.mo，且上游
    #     0.24 的该文件只有 8 条（登录/锁屏），桌面网格的 "Search apps…"、
    #     "Show All Apps"、"Lock Screen"、"Logout" 等字符串缺失，导致
    #     LANG=zh_CN 时 Phosh 自身仍是英文。
    #   * phosh-mobile-settings 完全没有中文 .mo。
    # 这里安装合并后的完整 phosh.mo（zh_Hans_CN 供 phosh 使用）与
    # phosh-mobile-settings.mo（zh_CN），两处 .po 源随仓库保存以便复核。
    # 遍历 debian_src/usr/share/locale/ 下全部 .mo（.po 源不入镜像）。
    if [[ -d "$DSRC/usr/share/locale" ]]; then
        while IFS= read -r -d '' mo; do
            local rel="${mo#"$DSRC"/}"
            mkdir -p "$RFS/$(dirname "$rel")"
            install -m 0644 "$mo" "$RFS/$rel"
        done < <(find "$DSRC/usr/share/locale" -type f -name '*.mo' -print0)
        ok "locale .mo: $(find "$DSRC/usr/share/locale" -type f -name '*.mo' | wc -l) 个已同步"
    fi

    # dbus-1/system-services 下全部激活文件（如 org.freedesktop.locale1.service）。
    if [[ -d "$DSRC/usr/share/dbus-1/system-services" ]]; then
        mkdir -p "$RFS/usr/share/dbus-1/system-services"
        for f in "$DSRC"/usr/share/dbus-1/system-services/*.service; do
            [[ -f "$f" ]] && install -m 0644 "$f" "$RFS/usr/share/dbus-1/system-services/$(basename "$f")"
        done
    fi

    # 预置 DNS，确保首次开机后立刻可解析
    printf "nameserver 223.5.5.5\nnameserver 119.29.29.29\nnameserver 8.8.8.8\n" > "$RFS/etc/resolv.conf"
    echo "rmx2111-debian" > "$RFS/etc/hostname"

    # 若宿主机存在 SSH 公钥，顺手写入 /root/.ssh/authorized_keys（仍保留密码登录）
    chmod 0700 "$RFS/root/.ssh"
    : > "$RFS/root/.ssh/authorized_keys"
    for pub in "$HOME"/.ssh/id_ed25519.pub "$HOME"/.ssh/id_rsa.pub; do
        [[ -f "$pub" ]] && cat "$pub" >> "$RFS/root/.ssh/authorized_keys"
    done
    if [[ -s "$RFS/root/.ssh/authorized_keys" ]]; then
        chmod 0600 "$RFS/root/.ssh/authorized_keys"
    else
        rm -f "$RFS/root/.ssh/authorized_keys"
    fi

    ok "静态图形栈、wmt-init、16 个固件与 Debian /init 注入完成"

    # 自检：debian_src/ 下的全部文件（.po 源除外）必须都已进入 rootfs，
    # 任何一个缺失都直接失败，避免再产出“看着完成、实际缺文件”的镜像。
    local missing=() rel
    while IFS= read -r rel; do
        case "$rel" in
            *.po|*/__pycache__/*) continue ;;
        esac
        [[ -e "$RFS/$rel" ]] || missing+=("$rel")
    done < <(cd "$DSRC" && find . -type f | sed 's#^\./##' | sort)
    if [[ ${#missing[@]} -gt 0 ]]; then
        printf '  %s✗%s debian_src 未同步到 rootfs: %s\n' "$c_red" "$c_off" "${missing[*]}" >&2
        die "overlay 自检失败（${#missing[@]} 个文件缺失）"
    fi
    ok "overlay 自检通过：debian_src 全部文件已在 rootfs 中"
}

image() {
    say "打包 ext4 镜像 (${SIZE_MB} MB, 4.14 兼容)"
    [[ -d "$RFS" ]] || die "先运行 $0 --stage1"

    rm -f "$IMG" "$IMG_GZ"
    truncate -s "${SIZE_MB}M" "$IMG" || die "truncate 失败"

    local fk=("$FAKEROOT")
    [[ -f "$FSTATE" ]] && fk+=(-i "$FSTATE")
    fk+=(--)

    "${fk[@]}" mkfs.ext4 -q -F -L debian -m 1 \
        -O ^orphan_file,^metadata_csum_seed \
        -d "$RFS" "$IMG" || die "mkfs.ext4 -d 失败"

    e2fsck -f -y "$IMG" >/dev/null 2>&1 || true
    ok "镜像: $IMG ($(stat -c%s "$IMG") bytes, MD5: $(md5sum "$IMG" | awk '{print $1}'))"

    say "生成压缩包（供 TWRP /tmp 内存盘高速推送）"
    gzip -1 -c "$IMG" > "$IMG_GZ" || die "gzip 失败"
    ok "压缩包: $IMG_GZ ($(stat -c%s "$IMG_GZ") bytes)"
}

case "${1:---all}" in
--stage1)  stage1 ;;
--overlay) overlay ;;
--image)   image ;;
--all)     stage1; overlay; image ;;
*) echo "用法: $0 [--stage1|--overlay|--image|--all]"; exit 1 ;;
esac
