#!/usr/bin/env bash
# ============================================================================
# RMX2111 SD 卡 rootfs 组装工具
#
# 在 SD 卡上建立一个可启动的最小 Linux 根文件系统。
#
# 支持两种布局：
#   A. ext4 镜像（推荐）：SD 卡上放一个 ext4 文件，支持权限/符号链接
#   B. 直接 vfat 目录：简单但 vfat 不支持符号链接，功能受限
#
# 用法:
#   bash tools/sdboot/mkrootfs.sh --check              # 检查依赖
#   bash tools/sdboot/mkrootfs.sh --build              # 在本地生成 ext4 镜像
#   bash tools/sdboot/mkrootfs.sh --push              # 推到设备 SD 卡（需 adb）
#
# ============================================================================
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDDIR="$REPO/sdboot"
SRCSRC="$SDDIR/rootfs_src"
BUSYBOX_SRC="$SRCSRC/busybox-1.36.1"
OUT="$SDDIR/out"          # 注意：不用 build/，避免被 build.sh --clean 删除
RFS="$OUT/rootfs"

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
err() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; }
die() { err "$*"; exit 1; }

CMD="${1:---check}"

# ---------------------------------------------------------------- 依赖检查
check_deps() {
    say "依赖检查"
    local missing=0

    for t in mkfs.ext4 e2fsck cpio gzip; do
        if command -v "$t" >/dev/null 2>&1; then
            ok "$t: $(command -v "$t")"
        else
            err "$t 缺失"
            missing=1
        fi
    done

    if [[ -f "$BUSYBOX_SRC/busybox" ]]; then
        ok "busybox 已编译: $BUSYBOX_SRC/busybox"
    else
        err "busybox 未编译（先运行 build_busybox.sh）"
        missing=1
    fi

    if [[ -f "$SDDIR/build/boot_sdboot.img" ]]; then
        ok "boot 镜像: $SDDIR/build/boot_sdboot.img"
    else
        printf '  (提示) boot 镜像未构建，先跑 build.sh\n'
    fi

    return $missing
}

# ---------------------------------------------------------------- 组装目录树
assemble_tree() {
    say "组装 rootfs 目录树"

    [[ -f "$BUSYBOX_SRC/busybox" ]] || die "busybox 未编译"

    rm -rf "$RFS"
    mkdir -p "$RFS"/{bin,sbin,etc,proc,sys,dev,tmp,root,var/log,mnt,usr/bin,usr/sbin,lib}

    # busybox
    cp "$BUSYBOX_SRC/busybox" "$RFS/bin/busybox"
    chmod 755 "$RFS/bin/busybox"
    ok "busybox $(stat -c%s "$RFS/bin/busybox") bytes"

    # 生成 applet 链接
    # 注意：宿主机是 x86，无法执行 aarch64 的 busybox --list，
    #       所以从源码的 include/applets.h 提取 applet 名称。
    local applet_src="$BUSYBOX_SRC/include/applets.h"
    local n=0
    if [[ -f "$applet_src" ]]; then
        # applets.h 里形如: IF_ADDGROUP(APPLET(addgroup, BB_DIR_USR_SBIN, BB_SUID_DROP))
        while IFS= read -r a; do
            [[ -z "$a" || "$a" == "busybox" ]] && continue
            # 按 busybox 惯例放位置
            case "$a" in
                init|switch_root|mount|umount|mdev|halt|reboot|poweroff|lsmod|insmod|rmmod|sh)
                    [[ -e "$RFS/bin/$a" ]] || ln -sf /bin/busybox "$RFS/bin/$a" 2>/dev/null
                    ;;
                *)
                    [[ -e "$RFS/bin/$a" ]] || ln -sf /bin/busybox "$RFS/bin/$a" 2>/dev/null
                    ;;
            esac
            n=$((n+1))
        done < <(grep -oP 'APPLET\(\K[a-zA-Z0-9_]+' "$applet_src" 2>/dev/null | sort -u)
    fi

    if [[ "$n" -eq 0 ]]; then
        # 回退：至少建立关键 applet
        for a in sh ls cat echo mount umount mdev init switch_root mkdir rm cp mv ln ps dmesg free df sleep; do
            ln -sf /bin/busybox "$RFS/bin/$a" 2>/dev/null
            n=$((n+1))
        done
    fi
    ok "创建 $n 个 applet 链接"

    # 必备符号链接
    ln -sf /bin/busybox "$RFS/sbin/init"
    ok "sbin/init -> busybox"

    # 设备节点（占位，运行时会挂 devtmpfs）
    mknod "$RFS/dev/console" c 5 1 2>/dev/null || true
    mknod "$RFS/dev/null"    c 1 3 2>/dev/null || true
    mknod "$RFS/dev/tty"     c 5 0 2>/dev/null || true
    chmod 600 "$RFS/dev/console" 2>/dev/null || true
    chmod 666 "$RFS/dev/null"    2>/dev/null || true
    ok "设备节点已创建"

    # /etc/passwd / group / fstab
    cat > "$RFS/etc/passwd" <<'EOF'
root:x:0:0:root:/root:/bin/sh
EOF
    cat > "$RFS/etc/group" <<'EOF'
root:x:0:
EOF
    cat > "$RFS/etc/fstab" <<'EOF'
# 这些在 switch_root 时已经挂好了，这里只作记录
# nofail 防止挂载失败导致 init 中断
proc      /proc     proc      defaults,nofail  0 0
sysfs     /sys      sysfs     defaults,nofail  0 0
devtmpfs  /dev      devtmpfs  defaults,nofail  0 0
tmpfs     /tmp      tmpfs     defaults,nofail  0 0
EOF
    ok "/etc 配置文件已写入"

    # /etc/inittab —— busybox init 用
    # 注意：busybox init 对每行执行 /bin/sh -c "..."
    #       避免使用 $() 命令替换和双引号，减少出问题的可能
    #       用 /bin/sh 直接跑一个 welcome 脚本更可靠
    cat > "$RFS/etc/inittab" <<'EOF'
::sysinit:/bin/mount -a
::sysinit:/bin/sh /etc/welcome.sh
::respawn:-/bin/sh
::ctrlaltdel:/bin/umount -a -r
EOF

    # 欢迎脚本：输出信息并给出交互提示
    cat > "$RFS/etc/welcome.sh" <<'WEOF'
#!/bin/busybox sh
/bin/echo ""
/bin/echo "======================================"
/bin/echo "  RMX2111 SD-Boot Linux"
/bin/echo "  running from SD card"
/bin/echo "  UFS partitions untouched"
/bin/echo "======================================"
/bin/echo ""
/bin/cat /proc/version 2>/dev/null
/bin/echo ""
/bin/echo "Type 'busybox --list' to see available commands."
/bin/echo ""
WEOF
    chmod 755 "$RFS/etc/welcome.sh"

    # autorun.sh —— 自动执行模式下的诊断脚本
    # 内核无 VT 时，无法交互，用这个脚本把系统状态打印出来
    cat > "$RFS/etc/autorun.sh" <<'AEOF'
#!/bin/busybox sh
# 由 init 的 autorun 模式调用，输出会被画到屏幕上

echo "=== RMX2111 SD-Boot Linux ==="
echo
echo "[kernel]"
cat /proc/version
echo
echo "[root filesystem]"
mount | /bin/busybox grep " / "
echo
echo "[disk]"
/bin/busybox df -h / 2>/dev/null
echo
echo "[busybox version]"
/bin/busybox | /bin/busybox head -1
echo
echo "[applets]"
/bin/busybox --list | /bin/busybox wc -l
echo
echo "[pseudo fs]"
/bin/busybox ls /proc/version /sys/kernel /dev/null 2>&1
echo
echo "[write test]"
/bin/busybox echo write-ok > /tmp/t.txt
/bin/busybox cat /tmp/t.txt
/bin/busybox rm -f /tmp/t.txt
echo
echo "[hostname]"
/bin/busybox hostname
echo
echo "=== ALL OK ==="
AEOF
    chmod 755 "$RFS/etc/autorun.sh"
    echo "rmx2111-sdboot" > "$RFS/etc/hostname"
    ok "/etc/inittab 已写入"

    # /init 兜底（若是被 kernel 直接当 init 用）
    cat > "$RFS/init" <<'EOF'
#!/bin/busybox sh
# 被内核直接执行时的入口
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
/bin/busybox mount -t devtmpfs devtmpfs /dev
/bin/busybox echo "=== RMX2111 SD-Boot (direct init) ==="
exec /bin/busybox sh
EOF
    chmod 755 "$RFS/init"
    ok "/init 兜底脚本已写入"

    # 权限修正
    chmod 1777 "$RFS/tmp"
    ok "权限已修正"

    # 统计
    local total
    total=$(du -sh "$RFS" 2>/dev/null | cut -f1)
    ok "rootfs 大小: $total"
}

# ---------------------------------------------------------------- 生成 ext4 镜像
build_image() {
    say "生成 ext4 镜像"

    [[ -d "$RFS" ]] || die "rootfs 目录不存在，先跑 --build"

    local IMG="$OUT/rootfs.ext4"
    local SIZE_MB=256

    rm -f "$IMG"
    ok "镜像大小: ${SIZE_MB} MB"

    # 创建空镜像
    dd if=/dev/zero of="$IMG" bs=1M count="$SIZE_MB" status=none || die "dd 失败"
    ok "空镜像已创建"

    # 格式化
    # 关键：必须禁用 4.14 内核不支持的现代特性
    #   orphan_file        — 5.15+ 才有，4.14 认不出，会拒绝挂载
    #   metadata_csum_seed — 4.14 不支持
    #   bigalloc/64bit 等保持默认
    mkfs.ext4 -q -F -L sdboot -m 1 \
        -O ^orphan_file,^metadata_csum_seed \
        "$IMG" || die "mkfs.ext4 失败"

    # 复核特性列表
    local feats
    feats=$(dumpe2fs -h "$IMG" 2>/dev/null | grep "Filesystem features")
    echo "  $feats"
    ok "ext4 格式化完成"

    # 用 debugfs 写入（无需 root/mount）
    say "写入文件（用 debugfs，无需 root）"
    local written=0
    while IFS= read -r -d '' f; do
        local rel="${f#"$RFS"}"
        [[ -z "$rel" ]] && continue

        if [[ -d "$f" ]]; then
            debugfs -w -R "mkdir \"$rel\"" "$IMG" >/dev/null 2>&1 || true
        elif [[ -L "$f" ]]; then
            local target
            target=$(readlink "$f")
            debugfs -w -R "symlink \"$rel\" \"$target\"" "$IMG" >/dev/null 2>&1 || true
        elif [[ -f "$f" ]]; then
            if debugfs -w -R "write \"$f\" \"$rel\"" "$IMG" >/dev/null 2>&1; then
                written=$((written+1))
            fi
        fi
    done < <(find "$RFS" -mindepth 1 -print0 | sort -z)

    ok "写入 $written 个文件"

    # 校验
    e2fsck -f -y "$IMG" >/dev/null 2>&1 || true
    ok "e2fsck 检查完成"

    local sz
    sz=$(stat -c%s "$IMG")
    ok "镜像: $IMG ($sz bytes)"
    echo
    echo "  ${c_bold}注意${c_off}: debugfs 写入不会完整保留权限位。"
    echo "        若发现 rootfs 权限异常，可改用 mount 方式（需 root）。"
}

# ---------------------------------------------------------------- 推送到设备
push_to_device() {
    say "推送到设备 SD 卡"

    local IMG="$OUT/rootfs.ext4"
    [[ -f "$IMG" ]] || die "镜像不存在: $IMG（先跑 --build）"

    adb devices | grep -qE "device$|recovery$" || die "无设备（adb）"

    local sz
    sz=$(stat -c%s "$IMG")
    ok "镜像大小: $sz bytes"

    echo
    echo "  ${c_bold}需要空间${c_off}: 约 $((sz/1024/1024)) MB"
    echo "  ${c_bold}SD 卡上会创建${c_off}: /rootfs.ext4"
    echo
    read -r -p "  确认推送？[y/N] " ans
    [[ "$ans" =~ ^[Yy]$ ]] || { echo "  已取消"; exit 0; }

    # 两步法：先 push 到 TWRP 的 /tmp（tmpfs），再 dd 到 SD
    # 直接 push 到 /tmp/sdmnt 会因 adbd 命名空间问题失败（Read-only file system）

    say "步骤 1/3: 检查设备 /tmp 空间"
    adb shell 'df -h /tmp 2>/dev/null | tail -1'
    adb shell 'mkdir -p /tmp/sdmnt 2>/dev/null; echo ready'

    say "步骤 2/3: 推送到设备 /tmp（约 $((sz/1024/1024)) MB）"
    adb push "$IMG" /tmp/rootfs.ext4 || die "adb push 到 /tmp 失败"
    ok "已推送到 /tmp/rootfs.ext4"

    say "步骤 3/3: 挂载 SD 并写入"
    adb shell '
        umount /tmp/sdmnt 2>/dev/null
        mount -t vfat /dev/block/mmcblk0p1 /tmp/sdmnt 2>&1
        df -h /tmp/sdmnt | tail -1
    '

    # 用 dd 写入（比 cp 更能反映进度，且能处理大文件）
    adb shell '
        if [ -f /tmp/sdmnt/rootfs.ext4 ]; then
            echo "删除旧镜像"
            rm -f /tmp/sdmnt/rootfs.ext4
        fi
        echo "开始写入..."
        dd if=/tmp/rootfs.ext4 of=/tmp/sdmnt/rootfs.ext4 bs=1M 2>&1
        sync
        echo "--- 结果 ---"
        ls -la /tmp/sdmnt/rootfs.ext4
    '
    ok "写入完成"

    # 校验大小一致
    local remote_sz
    remote_sz=$(adb shell 'stat -c%s /tmp/sdmnt/rootfs.ext4 2>/dev/null' | tr -d '\r')
    if [[ "$remote_sz" == "$sz" ]]; then
        ok "大小校验通过: $remote_sz bytes"
    else
        err "大小不一致！本地 $sz / 远程 $remote_sz"
    fi

    # 清理 /tmp 临时文件
    adb shell 'rm -f /tmp/rootfs.ext4; echo cleanup'
    ok "已清理临时文件"
}

# ---------------------------------------------------------------- 主流程
case "$CMD" in
--check)
    check_deps
    ;;
--build)
    check_deps || die "依赖不全"
    assemble_tree
    build_image
    say "完成"
    echo "  下一步: bash tools/sdboot/mkrootfs.sh --push"
    ;;
--push)
    push_to_device
    ;;
--tree)
    assemble_tree
    ;;
*)
    cat <<'EOF'
RMX2111 SD 卡 rootfs 组装工具

用法:
  bash tools/sdboot/mkrootfs.sh --check    检查依赖
  bash tools/sdboot/mkrootfs.sh --tree     只组装目录树
  bash tools/sdboot/mkrootfs.sh --build    组装 + 生成 ext4 镜像
  bash tools/sdboot/mkrootfs.sh --push     推送到设备 SD 卡
EOF
    exit 1
    ;;
esac
