#!/usr/bin/env bash
# ============================================================================
# RMX2111 SD-Boot 刷入辅助
#
# 封装刷入 + 验证 + 回滚，避免手打长路径。
#
# 用法:
#   bash tools/sdboot/flash.sh flash     # 刷入 build/boot_sdboot.img
#   bash tools/sdboot/flash.sh restore   # 恢复原厂 boot
#   bash tools/sdboot/flash.sh status    # 查看当前 boot 分区是哪个版本
#   bash tools/sdboot/flash.sh log       # 从 SD 卡读取 miniinit.log（需 TWRP）
# ============================================================================
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST_ROOT="${HOST_ROOT:-/home/bluesword/Projects/Realme_V5}"
BUILD="$REPO/sdboot/build"
BOOT_IMG="$BUILD/boot_sdboot.img"
STOCK_IMG="${SRC_BOOT:-$HOST_ROOT/backup/critical/boot.img}"

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
err() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; }

need_adb()  { adb devices | grep -qE "device$|recovery$" || { err "无设备（adb）"; exit 1; }; }
need_file() { [[ -f "$1" ]] || { err "文件不存在: $1"; exit 1; }; }

CMD="${1:-}"

case "$CMD" in
flash)
    say "刷入 SD-Boot 镜像"
    need_file "$BOOT_IMG"
    ok "镜像: $BOOT_IMG ($(stat -c%s "$BOOT_IMG") bytes)"

    echo
    echo "  ${c_bold}回滚命令（请记好）${c_off}"
    echo "    fastboot flash boot $STOCK_IMG"
    echo
    read -r -p "  确认继续？[y/N] " ans
    [[ "$ans" =~ ^[Yy]$ ]] || { echo "  已取消"; exit 0; }

    adb reboot bootloader
    sleep 3
    fastboot flash boot "$BOOT_IMG"
    fastboot reboot
    ok "刷入完成，观察屏幕"
    ;;

restore)
    say "恢复原厂 boot"
    need_file "$STOCK_IMG"
    ok "原厂镜像: $STOCK_IMG ($(stat -c%s "$STOCK_IMG") bytes)"
    read -r -p "  确认恢复？[y/N] " ans
    [[ "$ans" =~ ^[Yy]$ ]] || { echo "  已取消"; exit 0; }

    adb reboot bootloader
    sleep 3
    fastboot flash boot "$STOCK_IMG"
    fastboot reboot
    ok "已恢复原厂 boot"
    ;;

status)
    say "当前 boot 分区状态"
    need_adb
    adb shell 'dd if=/dev/block/by-name/boot bs=4096 count=1 2>/dev/null' \
    | python3 -c "
import sys, struct
d = sys.stdin.buffer.read()
if len(d) < 48:
    print('  读取失败')
    sys.exit(1)
ks, ka, rs, ra, ss, sa, tg, pg, hv, osr = struct.unpack('<10I', d[8:48])
print(f'  kernel_size  : {ks}')
print(f'  ramdisk_size : {rs}')
print(f'  dtb_size     : {struct.unpack(\"<I\", d[1648:1652])[0] if hv >= 2 else 0}')
print()
# 原厂 ramdisk = 1245416
if rs == 1245416:
    print('  => 原厂 ramdisk（未刷 SD-Boot）')
elif rs < 400000:
    print('  => 已刷自定义 ramdisk（SD-Boot 或实验版）')
else:
    print('  => 未知/其它 ramdisk')
"
    ;;

log)
    say "从 SD 卡读取 miniinit.log"
    need_adb
    adb shell 'mkdir -p /tmp/sdmnt 2>/dev/null; mount -t vfat /dev/block/mmcblk0p1 /tmp/sdmnt 2>/dev/null'
    adb shell 'ls -la /tmp/sdmnt/miniinit.log 2>/dev/null' || { err "SD 上无 miniinit.log"; exit 1; }
    echo
    adb shell 'cat /tmp/sdmnt/miniinit.log 2>/dev/null' | tail -60
    echo
    echo "  ${c_bold}提示${c_off}: 日志是追加写入的，旧内容会混在一起。"
    echo "        识别新记录：看 'LOGFILE' / 'devtmpfs_ok' 等新格式行。"
    ;;

clearlog)
    say "清空 SD 卡上的 miniinit.log"
    need_adb
    adb shell 'mkdir -p /tmp/sdmnt 2>/dev/null; mount -t vfat /dev/block/mmcblk0p1 /tmp/sdmnt 2>/dev/null'
    adb shell 'rm -f /tmp/sdmnt/miniinit.log && echo cleared'
    ok "已清空"
    ;;

*)
    cat <<'EOF'
RMX2111 SD-Boot 刷入辅助

用法:
  bash tools/sdboot/flash.sh flash      刷入 build/boot_sdboot.img
  bash tools/sdboot/flash.sh restore    恢复原厂 boot
  bash tools/sdboot/flash.sh status     查看 boot 分区当前版本
  bash tools/sdboot/flash.sh log        从 SD 读 miniinit.log（需 TWRP）
  bash tools/sdboot/flash.sh clearlog   清空 SD 上的日志
EOF
    exit 1
    ;;
esac
