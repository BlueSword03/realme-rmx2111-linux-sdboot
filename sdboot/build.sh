#!/usr/bin/env bash
# ============================================================================
# RMX2111 SD-Boot 工具链 —— 统一构建入口
#
# 设计目标：
#   1. 一条命令完成：编译 init -> 组装 ramdisk -> 重打包 boot.img -> 校验
#   2. 所有中间产物集中在 build/，可随时 clean
#   3. kernel 与 dtb 始终取自原厂备份，逐字节校验不被修改
#   4. 支持多种 ramdisk 模式（纯净 / 保留原厂结构）
#
# 用法:
#   bash tools/sdboot/build.sh                  # 默认：纯净 ramdisk
#   bash tools/sdboot/build.sh --keep-orig      # 保留原厂结构，仅换 init
#   bash tools/sdboot/build.sh --clean          # 清理后重建
#   bash tools/sdboot/build.sh --no-busybox     # 不附带 busybox
#
# 产物:
#   build/boot_sdboot.img     <- 可刷入的 boot 镜像
#   build/init                <- 编译出的静态 init
#   build/ramdisk.cpio.gz     <- 组装好的 ramdisk
# ============================================================================
set -euo pipefail

# ---------------------------------------------------------------- 路径配置
# REPO 指向本仓库根（linux_port-sdboot/）；
# HOST_ROOT 指向母工作区（Realme_V5/），原厂备份与 bootimg 工具仍在那里。
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST_ROOT="${HOST_ROOT:-/home/bluesword/Projects/Realme_V5}"
SDDIR="$REPO/sdboot"
BUILD="$SDDIR/build"
SRC_INIT="$SDDIR/init.c"

# 工具链（来自本机 LOS 源码树，已验证可用）
CLANG="/home/bluesword/android/lineage/prebuilts/clang/host/linux-x86/clang-r547379/bin/clang"
SYSROOT="/home/bluesword/android/lineage/prebuilts/build-tools/sysroots/aarch64-unknown-linux-musl"
RT="/home/bluesword/android/lineage/prebuilts/clang/host/linux-x86/clang-r547379/lib/clang/20/lib/linux/aarch64-unknown-linux-musl/lib/linux/libclang_rt.builtins-aarch64.a"

# 原厂镜像（kernel/dtb 的来源）
SRC_BOOT="${SRC_BOOT:-$HOST_ROOT/backup/critical/boot.img}"

# bootimg 工具
BOOTIMG="${BOOTIMG:-$HOST_ROOT/scripts/bootimg.py}"

# ---------------------------------------------------------------- Linux cmdline
# 这是 SD-Boot Linux 启动参数的**唯一权威定义**；scripts/build_linux_vt_boot.sh
# 会优先读取本脚本写出的 build/linux_cmdline.txt，避免两份列表漂移。
#
# 开关含义（全部为 cmdline 隔离，原厂 Android 13 不带这些参数时行为零变化）：
#   oplus_charger.std_psy=1   标准 power_supply ABI（uV/uA/uAh）       补丁 #6
#   leds_mtk_disp.std_bl=1    标准 /sys/class/backlight/lcd-backlight  补丁 #7
#   rmx_linux_dpms=1          真硬件息屏 + 触屏/背光唤醒恢复            补丁 #8
#   rmx_drm_render=1          按需开启 DRIVER_RENDER（/dev/dri/renderD128） 补丁 #10
LINUX_CMDLINE="${LINUX_CMDLINE:-bootopt=64S3,32N2,64N2 buildvariant=user oplus_charger.std_psy=1 leds_mtk_disp.std_bl=1 rmx_linux_dpms=1 rmx_drm_render=1}"

# ---------------------------------------------------------------- 参数解析
MODE="clean_ramdisk"
CLEAN=0
USE_BUSYBOX=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --keep-orig)  MODE="keep_orig"; shift ;;
        --clean)      CLEAN=1; shift ;;
        --no-busybox) USE_BUSYBOX=0; shift ;;
        -h|--help)    sed -n '2,30p' "$0"; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 1 ;;
    esac
done

# ---------------------------------------------------------------- 输出辅助
c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
err() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; }
die() { err "$*"; exit 1; }

# ---------------------------------------------------------------- 清理
if [[ "$CLEAN" == "1" ]]; then
    say "清理构建目录"
    rm -rf "$BUILD"
    ok "已清理 $BUILD"
fi

mkdir -p "$BUILD"

# ---------------------------------------------------------------- 环境检查
say "环境检查"
[[ -x "$CLANG" ]]      || die "clang 不存在: $CLANG"
[[ -d "$SYSROOT" ]]    || die "musl sysroot 不存在: $SYSROOT"
[[ -f "$RT" ]]         || die "compiler-rt 不存在: $RT"
[[ -f "$SRC_INIT" ]]   || die "init.c 不存在: $SRC_INIT"
[[ -f "$SRC_BOOT" ]]   || die "原厂 boot.img 不存在: $SRC_BOOT"
[[ -f "$BOOTIMG" ]]    || die "bootimg.py 不存在: $BOOTIMG"
ok "clang: $("$CLANG" --version | head -1 | cut -c1-60)"

# ---------------------------------------------------------------- 编译 init
say "编译静态 init (aarch64 musl)"
"$CLANG" --target=aarch64-linux-musl \
         --sysroot="$SYSROOT" \
         -static -O2 \
         -rtlib=compiler-rt --unwindlib=none \
         -o "$BUILD/init" "$SRC_INIT" "$RT"
file "$BUILD/init" | sed 's/^/  /'
ok "init 大小 $(stat -c%s "$BUILD/init") bytes"

# ---------------------------------------------------------------- 组装 ramdisk
say "组装 ramdisk (模式: $MODE)"
RD="$BUILD/ramdisk_root"
rm -rf "$RD"

if [[ "$MODE" == "keep_orig" ]]; then
    # 解原厂 boot 拿到 ramdisk
    [[ -d "$BUILD/boot_unpack" ]] || \
        python3 "$BOOTIMG" unpack "$SRC_BOOT" "$BUILD/boot_unpack/" >/dev/null
    mkdir -p "$RD"
    ( cd "$RD" && gzip -dc "$BUILD/boot_unpack/ramdisk" | cpio -idm --quiet 2>/dev/null ) || true
    chmod -R u+rwX "$RD" 2>/dev/null || true

    # 关键：移除 Magisk 包装层，否则它会先接管 /init
    rm -rf "$RD/overlay.d" "$RD/.backup" 2>/dev/null || true
    ok "已移除 Magisk 残留 (overlay.d / .backup)"

    # 保留原厂 init 作参考
    [[ -f "$RD/init" ]] && cp "$RD/init" "$BUILD/init.android_orig" && \
        ok "原厂 init 已保存为 build/init.android_orig"
else
    # 纯净模式：只放必要目录
    mkdir -p "$RD"/{dev/graphics,proc,sys,mnt/sd,tmp,root}
    ok "纯净目录结构已建立"
fi

# 放入我们的 init
cp "$BUILD/init" "$RD/init"
chmod 755 "$RD/init"
ok "init 已装入 ramdisk"

# 可选 busybox
if [[ "$USE_BUSYBOX" == "1" ]] && [[ -f "$SDDIR/busybox" ]]; then
    cp "$SDDIR/busybox" "$RD/busybox"
    chmod 755 "$RD/busybox"
    mkdir -p "$RD/bin"
    ln -sf /busybox "$RD/bin/sh"
    ok "busybox 已附带"
fi

# 安全检查：绝不能有 Magisk 残留进入纯净模式
if [[ "$MODE" == "clean_ramdisk" ]]; then
    if find "$RD" \( -name "magisk*" -o -name "init-ld*" \) 2>/dev/null | grep -q .; then
        die "纯净 ramdisk 中检测到 Magisk 残留"
    fi
fi

# 打包
( cd "$RD" && find . -print0 | cpio --null -o -H newc --quiet 2>/dev/null | gzip -9 ) \
    > "$BUILD/ramdisk.cpio.gz"
ok "ramdisk.cpio.gz $(stat -c%s "$BUILD/ramdisk.cpio.gz") bytes"

# ---------------------------------------------------------------- 打包 boot.img
say "重打包 boot.img"
[[ -d "$BUILD/boot_unpack" ]] || \
    python3 "$BOOTIMG" unpack "$SRC_BOOT" "$BUILD/boot_unpack/" >/dev/null
ok "原厂 kernel/dtb 已提取"

python3 "$BOOTIMG" repack "$BUILD/boot_unpack/" "$BUILD/boot_sdboot.img" \
    --ramdisk "$BUILD/ramdisk.cpio.gz" \
    --cmdline "$LINUX_CMDLINE" >/dev/null
ok "boot_sdboot.img $(stat -c%s "$BUILD/boot_sdboot.img") bytes"
printf '%s\n' "$LINUX_CMDLINE" > "$BUILD/linux_cmdline.txt"
ok "cmdline: $LINUX_CMDLINE"

# ---------------------------------------------------------------- 完整性校验
say "完整性校验"
python3 - "$SRC_BOOT" "$BUILD/boot_sdboot.img" <<'PYEOF'
import sys, struct

def sections(path):
    d = open(path, 'rb').read()
    ks, ka, rs, ra, ss, sa, tg, pg, hv, osr = struct.unpack('<10I', d[8:48])
    al = lambda n: (n + pg - 1) // pg * pg
    ko = pg
    ro = al(ko + ks)
    so = al(ro + rs)
    do = al(so + ss)
    dsz = struct.unpack('<I', d[1648:1652])[0] if hv >= 2 else 0
    return {'kernel': d[ko:ko+ks], 'dtb': d[do:do+dsz],
            'ks': ks, 'rs': rs, 'dsz': dsz, 'pg': pg, 'hv': hv,
            'addr': (hex(ka), hex(ra), hex(tg))}

a = sections(sys.argv[1])
b = sections(sys.argv[2])

k_ok = a['kernel'] == b['kernel']
d_ok = a['dtb'] == b['dtb']

print(f"  kernel    : {a['ks']:>10} -> {b['ks']:<10} {'✓ 未变' if k_ok else '✗ 被修改'}")
print(f"  dtb       : {a['dsz']:>10} -> {b['dsz']:<10} {'✓ 未变' if d_ok else '✗ 被修改'}")
print(f"  ramdisk   : {a['rs']:>10} -> {b['rs']:<10} {'✓ 已替换' if a['rs'] != b['rs'] else '(未变)'}")
print(f"  page_size : {b['pg']}   header_version: {b['hv']}")

if not k_ok:
    print("\n  \033[31m错误: kernel 被修改，这会改变驱动能力！\033[0m")
    sys.exit(1)
if not d_ok:
    print("\n  \033[31m错误: dtb 被修改！\033[0m")
    sys.exit(1)

print("\n  \033[32m✓ kernel 与 dtb 逐字节未变，仅 ramdisk 被替换\033[0m")
PYEOF

# ---------------------------------------------------------------- 完成
say "构建完成"
cat <<EOF

  ${c_bold}产物${c_off}
    $(printf '%-46s' "$BUILD/boot_sdboot.img") $(stat -c%s "$BUILD/boot_sdboot.img") bytes
    $(printf '%-46s' "$BUILD/init")             $(stat -c%s "$BUILD/init") bytes
    $(printf '%-46s' "$BUILD/ramdisk.cpio.gz")  $(stat -c%s "$BUILD/ramdisk.cpio.gz") bytes

  ${c_bold}刷入${c_off}
    adb reboot bootloader
    fastboot flash boot $BUILD/boot_sdboot.img
    fastboot reboot

  ${c_bold}回滚（恢复原厂）${c_off}
    fastboot flash boot $HOST_ROOT/backup/critical/boot.img

  ${c_bold}验证要点${c_off}
    屏幕应显示 "MINI INIT" 标题 + 红/绿色块 + 绿色日志
    关键日志行: devtmpfs_ok=1  MOUNT OK  SD RESULT 1  LOGFILE rc=3

EOF
