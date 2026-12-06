#!/usr/bin/env bash
# ============================================================================
# 构建 Alpine Linux rootfs（含 Python）
#
# 为什么用 Alpine：
#   - musl + aarch64，和我们的内核/工具链匹配
#   - 自带 apk 包管理，装软件一条命令
#   - minirootfs 只有 3.9 MB，解压 10 MB
#
# 用法:
#   bash tools/sdboot/mkalpine.sh --fetch     下载 minirootfs
#   bash tools/sdboot/mkalpine.sh --build     组装（含 Python）
#   bash tools/sdboot/mkalpine.sh --image     生成 ext4 镜像
#   bash tools/sdboot/mkalpine.sh --gui       只增量更新图形栈（推荐）
#   bash tools/sdboot/mkalpine.sh --all       一条龙（会清空重建）
# ============================================================================
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDDIR="$REPO/sdboot"
ALP="$SDDIR/alpine"
OUT="$SDDIR/out"
RFS="$OUT/alpine_rootfs"

ALPINE_VER="3.20.0"
ALPINE_URL="https://dl-cdn.alpinelinux.org/alpine/v3.20/releases/aarch64/alpine-minirootfs-${ALPINE_VER}-aarch64.tar.gz"

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
err() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; }
die() { err "$*"; exit 1; }

fetch() {
    say "下载 Alpine minirootfs"
    mkdir -p "$ALP"
    if [[ -f "$ALP/minirootfs.tar.gz" ]]; then
        ok "已存在，跳过"
        return 0
    fi
    curl -sSL -o "$ALP/minirootfs.tar.gz" "$ALPINE_URL" || die "下载失败"
    ok "$(stat -c%s "$ALP/minirootfs.tar.gz") bytes"
}

# ---------------------------------------------------------------------------
# 把 GUI 程序与启动脚本装进 rootfs（单一事实来源，避免与 out/alpine_rootfs 漂移）
# ---------------------------------------------------------------------------
install_gui() {
    say "安装图形栈"
    local SRC="$SDDIR/rootfs_src"
    local GFX="$REPO/gfx/dist"

    [[ -d "$GFX" ]] || die "先构建 tools/gfx/dist（见 docs/调研/RMX2111_图形界面与触摸实现.md）"
    [[ -d "$SRC" ]] || die "缺少 $SRC"

    mkdir -p "$RFS/opt/kms" "$RFS/sbin" "$RFS/etc/local.d"
    for b in kms-display panel statusd kmsctl tapd; do
        [[ -f "$GFX/$b" ]] || die "缺少 $GFX/$b"
        install -m 0755 "$GFX/$b" "$RFS/opt/kms/$b"
    done
    ok "5 个程序 -> /opt/kms"

    # 诊断工具（可选）：电源与 WiFi 探针
    for t in probe_power probe_wifi; do
        if [[ -f "$GFX/$t" ]]; then
            install -m 0755 "$GFX/$t" "$RFS/opt/kms/$t"
        fi
    done
    ok "诊断工具 -> /opt/kms/probe_{power,wifi}"

    for f in start-gui gui-watchdog ramroot wifi-up; do
        if [[ -f "$SRC/sbin/$f" ]]; then
            install -m 0755 "$SRC/sbin/$f" "$RFS/sbin/$f"
        fi
    done
    if [[ -f "$GFX/wmt-init" ]]; then
        install -m 0755 "$GFX/wmt-init" "$RFS/sbin/wmt-init"
    fi
    ok "脚本与 wmt-init -> /sbin"

    # WiFi / CONSYS WMT 固件：内核 request_firmware() 在 /lib/firmware 下查找。
    # 包括 WMT_SOC.cfg、soc2_0_{patch,ram}_*_hdr.bin（由 wmt-init 通过 /dev/stpwmt 告知内核）
    # 以及 gen4m 的 WIFI_RAM_CODE_soc2_0_*.bin（plat/mt6853 按 A-die 0x6631/0x6635 自动选 c/d）。
    mkdir -p "$RFS/lib/firmware"
    if [[ -d "$REPO/gfx/firmware" ]]; then
        local fwcnt=0
        for fw in "$REPO"/gfx/firmware/WIFI_RAM_CODE_* "$REPO"/gfx/firmware/soc2_0_*_hdr.bin "$REPO"/gfx/firmware/*.cfg; do
            [[ -f "$fw" ]] || continue
            install -m 0644 "$fw" "$RFS/lib/firmware/$(basename "$fw")"
            fwcnt=$((fwcnt+1))
        done
        if [[ $fwcnt -gt 0 ]]; then
            ok "$fwcnt 个 WiFi/WMT 固件 -> /lib/firmware"
        fi
    else
        err "缺少 gfx/firmware/（WiFi 固件，驱动将无法加载）"
    fi

    # TTF 字体：kms-display 的 ttext 命令按 /usr/share/fonts/DejaVuSans.ttf 加载。
    # 缺失时程序会退回 8x8 点阵并打印提示，不会白屏。
    if [[ -f "$REPO/gfx/fonts/DejaVuSans.ttf" ]]; then
        mkdir -p "$RFS/usr/share/fonts"
        install -m 0644 "$REPO/gfx/fonts/DejaVuSans.ttf" "$RFS/usr/share/fonts/DejaVuSans.ttf"
        install -m 0644 "$REPO/gfx/fonts/DejaVuSans-Bold.ttf" "$RFS/usr/share/fonts/DejaVuSans-Bold.ttf" 2>/dev/null
        ok "TTF 字体 -> /usr/share/fonts"
    else
        err "缺少 gfx/fonts/DejaVuSans.ttf（ttext 将不可用）"
    fi

    install -m 0755 "$SRC/init" "$RFS/init"
    install -m 0755 "$SRC/etc/local.d/boot.sh" "$RFS/etc/local.d/boot.sh"
    ok "/init 与 /etc/local.d/boot.sh"

    # 背光节点在 MTK 上是 LED class，给一个稳定的符号链接方便脚本使用
    mkdir -p "$RFS/run"
}

build() {
    say "组装 Alpine rootfs"
    [[ -f "$ALP/minirootfs.tar.gz" ]] || die "先运行 --fetch"

    # 危险操作守卫：完整重建会丢掉 python、工具链、离线包等增量内容。
    # 只更新图形栈时请用 --gui，不要用 --build。
    if [[ -d "$RFS" && $(find "$RFS" -type f 2>/dev/null | wc -l) -gt 500 ]]; then
        if [[ "${FORCE_REBUILD:-0}" != "1" ]]; then
            err "检测到已有 rootfs（$(find "$RFS" -type f | wc -l) 个文件），--build 会清空重建"
            err "只更新图形栈请用: $0 --gui"
            err "确实要重建请: FORCE_REBUILD=1 $0 --build"
            return 1
        fi
        ok "FORCE_REBUILD=1，清空重建"
    fi

    rm -rf "$RFS"
    mkdir -p "$RFS"
    tar xzf "$ALP/minirootfs.tar.gz" -C "$RFS" 2>/dev/null || die "解压失败"
    ok "解压完成"

    # 关键：Alpine 的 apk 需要网络，但我们在构建时不用
    # 改为直接放入预配置 + 离线包

    # 配置 DNS（运行时可能需要）
    cat > "$RFS/etc/resolv.conf" <<'EOF'
nameserver 223.5.5.5
nameserver 8.8.8.8
EOF

    # 配置 apk 仓库
    cat > "$RFS/etc/apk/repositories" <<'EOF'
https://dl-cdn.alpinelinux.org/alpine/v3.20/main
https://dl-cdn.alpinelinux.org/alpine/v3.20/community
EOF

    # 我们的 init 会自动挂载这些，但保留 fstab 方便手动排查
    cat > "$RFS/etc/fstab" <<'EOF'
proc      /proc  proc      defaults  0 0
sysfs     /sys   sysfs     defaults  0 0
devpts    /dev/pts devpts  defaults  0 0
tmpfs     /tmp   tmpfs     defaults  0 0
EOF

    # 欢迎脚本
    cat > "$RFS/etc/motd" <<'EOF'

===========================================
  RMX2111 SD-Boot Linux (Alpine)
  Running from SD card
===========================================

EOF

    # 覆盖 /etc/inittab（Alpine 默认的 sysinit 太多，简化）
    cat > "$RFS/etc/inittab" <<'EOF'
::sysinit:/bin/sh /etc/local.d/boot.sh
::respawn:-/bin/login
::ctrlaltdel:/sbin/reboot
::shutdown:/bin/umount -a -r
EOF

    mkdir -p "$RFS/etc/local.d"
    cat > "$RFS/etc/local.d/boot.sh" <<'EOF'
#!/bin/sh
/bin/mount -a
hostname rmx2111
echo "Alpine booted from SD card" 
EOF
    chmod 755 "$RFS/etc/local.d/boot.sh"

    # 我们要在 init.c 里直接 exec 的入口
    cat > "$RFS/init" <<'EOF'
#!/bin/sh
mount -t proc proc /proc 2>/dev/null
mount -t sysfs sysfs /sys 2>/dev/null
mount -t devtmpfs devtmpfs /dev 2>/dev/null
mount -t devpts devpts /dev/pts 2>/dev/null
mount -t tmpfs tmpfs /tmp 2>/dev/null
hostname rmx2111
echo ""
echo "==========================================="
echo "  RMX2111 SD-Boot - Alpine Linux"
echo "==========================================="
echo ""
exec /bin/sh -i
EOF
    chmod 755 "$RFS/init"

    install_gui

    local sz
    sz=$(du -sh "$RFS" 2>/dev/null | cut -f1)
    ok "rootfs 大小: $sz"
}

image() {
    say "生成 ext4 镜像"
    [[ -d "$RFS" ]] || die "先运行 --build"

    local IMG="$OUT/alpine.ext4"
    local SIZE_MB=512

    rm -f "$IMG"
    dd if=/dev/zero of="$IMG" bs=1M count="$SIZE_MB" status=none || die "dd 失败"
    mkfs.ext4 -q -F -L alpine -m 1 -O ^orphan_file,^metadata_csum_seed "$IMG" || die "mkfs 失败"
    ok "镜像 ${SIZE_MB} MB，ext4（4.14 兼容）"

    say "写入文件"
    local written=0
    while IFS= read -r -d '' f; do
        local rel="${f#"$RFS"}"
        [[ -z "$rel" ]] && continue
        if [[ -d "$f" ]]; then
            debugfs -w -R "mkdir \"$rel\"" "$IMG" >/dev/null 2>&1 || true
        elif [[ -L "$f" ]]; then
            local t; t=$(readlink "$f")
            debugfs -w -R "symlink \"$rel\" \"$t\"" "$IMG" >/dev/null 2>&1 || true
        elif [[ -f "$f" ]]; then
            if debugfs -w -R "write \"$f\" \"$rel\"" "$IMG" >/dev/null 2>&1; then
                written=$((written+1))
            fi
        fi
    done < <(find "$RFS" -mindepth 1 -print0 | sort -z)

    ok "写入 $written 个文件"
    e2fsck -f -y "$IMG" >/dev/null 2>&1 || true
    ok "镜像: $IMG ($(stat -c%s "$IMG") bytes)"
}

gui() {
    # 增量更新：只替换图形栈与启动脚本，不动 python / 工具链 / 离线包
    say "增量更新图形栈"
    [[ -d "$RFS" ]] || die "rootfs 不存在，先运行 $0 --build"
    install_gui
    image
}

case "${1:---all}" in
--fetch) fetch ;;
--build) build ;;
--gui)   gui ;;
--image) image ;;
--all) fetch; build; image ;;
*) echo "用法: $0 [--fetch|--build|--gui|--image|--all]"; exit 1 ;;
esac
