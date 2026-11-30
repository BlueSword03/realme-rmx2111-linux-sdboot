#!/usr/bin/env bash
# ============================================================================
# 尝试用 LOS 的 clang 20 编译 RMX2111 原厂内核（4.14.186）
#
# 背景：
#   - 原厂内核用 Android clang 11 编译（从 /proc/version 确认）
#   - prebuilts 里的 GCC 4.9 不认识 -mtune=cortex-a55，编不了
#   - 可用的 clang 是 20 和 21，比原厂新 9 个大版本
#
# 已知问题：
#   - MTK 内核有 119 个 include 目录，原厂构建通过 Android 构建系统
#     全局注入路径，不在 Makefile 里。本脚本手动把它们拼进 KCFLAGS。
#   - 170 个头文件重名，需要排除互斥目录（如 gen4m 的 pcie/sdio/usb hif）
#
# 用法:
#   bash build-kernel.sh prepare     # 准备 include 路径列表
#   bash build-kernel.sh try         # 编译一个目标文件验证
#   bash build-kernel.sh full        # 完整编译（耗时长）
# ============================================================================
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HOST_ROOT="${HOST_ROOT:-/home/bluesword/Projects/Realme_V5}"
KSRC="${KSRC:-$HOST_ROOT/sanba0519-OPPO-Realme_kernel_4.14_MT6853}"

CLANGDIR="${CLANGDIR:-/home/bluesword/android/lineage/prebuilts/clang/host/linux-x86/clang-r547379/bin}"
GCCDIR="${GCCDIR:-/home/bluesword/android/lineage/prebuilts/gcc/linux-x86/aarch64/aarch64-linux-android-4.9/bin}"

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
err() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; }
die() { err "$*"; exit 1; }

[[ -d "$KSRC" ]] || die "找不到内核源码: $KSRC"
[[ -x "$CLANGDIR/clang" ]] || die "找不到 clang: $CLANGDIR/clang"
[[ -x "$GCCDIR/aarch64-linux-android-ld" ]] || die "找不到 binutils: $GCCDIR"

INC_LIST="$REPO/build/include-paths.txt"
mkdir -p "$REPO/build"

# 生成 include 路径列表
#
# 排除规则（重名头文件的主要来源，且与本平台无关）：
#   - gen4m 的 hif/{ehpi,pcie,sdio,usb}：只有 axi 是与 SOC2_2X2 对应的
#   - 其他平台的 spm/mt676x、mt678x、mt679x 等
prepare() {
    say "生成 include 路径列表"
    cd "$KSRC" || die "cd 失败"

    local tmp; tmp=$(mktemp)
    find drivers/misc/mediatek -type d -name include 2>/dev/null \
        | grep -vE 'hif/(ehpi|pcie|sdio|usb)/include$' \
        | grep -vE '/(mt6765|mt6768|mt6771|mt6779|mt6781|mt6785|mt6797|mt6799|mt6873|mt6885|mt6893|mt8183|mt8195|mt8167)/' \
        | sort -u > "$tmp"

    local n; n=$(wc -l < "$tmp")
    sed 's|^|-I$(srctree)/|' "$tmp" > "$INC_LIST"
    ok "$n 个 include 目录（已排除互斥 HIF 与其他平台）"

    # 同时把 include 目录下的子目录也加上（部分头文件在子目录里）
    find drivers/misc/mediatek -type d -name include 2>/dev/null \
        | grep -vE 'hif/(ehpi|pcie|sdio|usb)/include$' \
        | while read -r d; do find "$d" -mindepth 1 -maxdepth 2 -type d 2>/dev/null; done \
        | sort -u | sed 's|^|-I$(srctree)/|' >> "$INC_LIST"

    # 平台相关路径：CONFIG_MTK_PLATFORM = mt6853 对应的各模块源码目录
    # 这些目录不在 *include* 命名下，普通规则抓不到
    local plat; plat=$(grep -E '^CONFIG_MTK_PLATFORM=' "$KSRC/.config" | head -1 | sed 's/.*="\(.*\)"/\1/')
    ok "平台: ${plat:-未识别}"

    # TEE 版本来自配置（TRUSTONIC_TEE_VERSION="500"），硬编码 410 会找错目录
    local tee_ver; tee_ver=$(grep -E '^CONFIG_TRUSTONIC_TEE_VERSION=' "$KSRC/.config" | head -1 | sed 's/.*="\(.*\)"/\1/'); tee_ver=${tee_ver:-500}
    ok "TEE 版本: $tee_ver"

    local extra_inc=(
      "drivers/misc/mediatek/ccu/src/$plat/ccu_ext_interface"
      "drivers/misc/mediatek/adsp/$plat"
      "drivers/misc/mediatek/base/power/ppm_v3/src/mach/$plat"
      "drivers/misc/mediatek/typec/tcpc/inc"
      "drivers/misc/mediatek/gud/${tee_ver}/MobiCoreDriver/public"
      "drivers/misc/mediatek/gud/${tee_ver}/MobiCoreDriver/mci"
      "drivers/misc/mediatek/typec/tcpc"
      "drivers/misc/mediatek/eccci"
      "drivers/misc/mediatek/flashlight"
      "drivers/misc/mediatek/flashlight/richtek"
      "drivers/misc/mediatek/apusys/reviser/1.0"
      "drivers/misc/mediatek/sspm/v1"
      "drivers/mmc/host/mediatek/ComboA"
      "drivers/staging/android/ion"
      "drivers/scsi/ufs"
      "drivers/misc/mediatek/m4u"
      # 第二轮补的：来自实际编报错
      "drivers/misc/mediatek/video/$plat/m4u/$plat"
      "drivers/misc/mediatek/video/$plat"
      "drivers/misc/mediatek/gud/${tee_ver}/MobiCoreDriver/public/GP"
      "drivers/misc/mediatek/base/power/swpm_v1/$plat"
      "drivers/iommu"
      "drivers/misc/mediatek/mmdvfs"
      "drivers/misc/mediatek/mdp/$plat"
      "drivers/misc/mediatek/mdp"
      "drivers/misc/mediatek/cameraisp/src/isp_50/inc"
      "drivers/misc/mediatek/tee_sanity"
      "drivers/misc/mediatek/twam"
      # 带路径前缀的引用需要其父目录在 -I 里
      "drivers/misc/mediatek/ccu/src/$plat"
      "drivers/misc/mediatek/gud/${tee_ver}/MobiCoreDriver"
      "drivers/misc/mediatek/sspm"
      "drivers/misc/mediatek/cameraisp/src/isp_50"
      "drivers/misc/mediatek/cameraisp/src/isp_50/inc"
      # 被 #include "./xxx.h" 相对路径引用的文件，需其所在目录在 -I 里
      "include/linux/sched_assist"
      "drivers/misc/mediatek/perf"
      "drivers/gpu/drm/mediatek"
      "drivers/misc/mediatek/base/power/slbc"
      "drivers/misc/mediatek/thermal/common/coolers"
    )
    local added=0
    for e in "${extra_inc[@]}"; do
        if [[ -d "$KSRC/$e" ]]; then
            echo "-I\$(srctree)/$e" >> "$INC_LIST"
            added=$((added+1))
        fi
    done
    # 去重
    sort -u "$INC_LIST" -o "$INC_LIST"
    ok "额外补 $added 个平台相关路径"

    local total; total=$(wc -l < "$INC_LIST")
    ok "含子目录后共 $total 条 -I 路径 -> $INC_LIST"
}

# 构造 make 参数
make_args() {
    local extra=("$@")
    printf '%s\n' \
        "ARCH=arm64" \
        "CC=clang" \
        "CLANG_TRIPLE=aarch64-linux-gnu-" \
        "CROSS_COMPILE=aarch64-linux-android-" \
        "CROSS_COMPILE_ARM32=arm-linux-androideabi-" \
        "AR=$GCCDIR/aarch64-linux-android-ar" \
        "NM=$GCCDIR/aarch64-linux-android-nm" \
        "OBJCOPY=$GCCDIR/aarch64-linux-android-objcopy" \
        "OBJDUMP=$GCCDIR/aarch64-linux-android-objdump" \
        "LD=$GCCDIR/aarch64-linux-android-ld" \
        "STRIP=$GCCDIR/aarch64-linux-android-strip" \
        "${extra[@]}"
}

run_make() {
    export PATH="$CLANGDIR:/home/bluesword/Projects/Realme_V5/linux_port-sdboot/toolchain:$PATH"
    cd "$KSRC" || die "cd 失败"

    [[ -f .config ]] || die ".config 不存在，先复制 kernel.config"
    [[ -f "$INC_LIST" ]] || prepare

    # 把 include 路径展开成实际的 -I 参数
    local incflags=""
    while read -r p; do
        local real="${p#-I\$(srctree)/}"
        incflags+=" -I$KSRC/$real"
    done < "$INC_LIST"

    local args; mapfile -t args < <(make_args "$@")
    make "${args[@]}" KCFLAGS="$incflags"
}

cmd_try() {
    say "编译单个目标文件验证工具链"
    run_make kernel/sched/core.o 2>&1 \
        | grep -vE 'warning: ignoring unsupported|choice value used|deprecated|^\s*\||^\s*[0-9]+ \|' \
        | tail -25
    ok "（看上面是否有 fatal error）"
}

cmd_full() {
    say "完整编译（可能耗时 20-40 分钟，出错即停）"
    local log="$REPO/build/kernel-build.log"
    run_make -j"$(nproc)" Image -k >"$log" 2>&1
    local rc=$?
    ok "日志: $log"
    printf '\n  最后 30 行:\n'
    tail -30 "$log" | sed 's/^/    /'

    if [[ -f "$KSRC/arch/arm64/boot/Image" ]]; then
        ok "生成 arch/arm64/boot/Image ($(stat -c%s "$KSRC/arch/arm64/boot/Image") bytes)"
    else
        err "未生成 Image"
        printf '\n  fatal error 统计（按出现次数）:\n'
        grep -oE "fatal error: '[^']+'" "$log" | sort | uniq -c | sort -rn | head -15 | sed 's/^/    /'
    fi
    exit $rc
}

case "${1:-prepare}" in
prepare) prepare ;;
try)     cmd_try ;;
full)    cmd_full ;;
*) echo "用法: $0 [prepare|try|full]"; exit 1 ;;
esac