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
OBJ="$REPO/build/kernel-out"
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
    local plat; plat=$(grep -E '^CONFIG_MTK_PLATFORM=' "$OBJ/.config" 2>/dev/null | head -1 | sed 's/.*="\(.*\)"/\1/')
    ok "平台: ${plat:-未识别}"

    # TEE 版本来自配置（TRUSTONIC_TEE_VERSION="500"），硬编码 410 会找错目录
    local tee_ver; tee_ver=$(grep -E '^CONFIG_TRUSTONIC_TEE_VERSION=' "$OBJ/.config" 2>/dev/null | head -1 | sed 's/.*="\(.*\)"/\1/'); tee_ver=${tee_ver:-500}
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
    # ---------------------------------------------------------------------
    # 自动补齐所有 MT6853 平台目录
    #
    # 之前是手工列举，漏一个就报一个错，来回了五轮。这些目录有的叫
    # inc、有的叫 include、有的什么后缀都没有，无法用通配符一次抓全，
    # 所以直接按"路径里含 $plat"来收。
    # ---------------------------------------------------------------------
    local auto=0
    find drivers -type d -path "*$plat*" 2>/dev/null | while read -r d; do
        # 只收可能放头文件的目录
        case "$d" in
            */test*|*/Test*|*/dvt*) continue ;;
        esac
        echo "-I\$(srctree)/$d"
    done >> "$INC_LIST"
    auto=$(find drivers -type d -path "*$plat*" 2>/dev/null | grep -vcE '/(test|Test|dvt)')
    ok "自动补 $auto 个平台目录"

    # kree（GenieZone TEE 公共头）—— 独立于平台目录，单独加
    if [[ -d "$KSRC/drivers/misc/mediatek/geniezone/public" ]]; then
        echo "-I\$(srctree)/drivers/misc/mediatek/geniezone/public" >> "$INC_LIST"
        ok "补 geniezone/public（kree 头文件）"
    fi

    # ---------------------------------------------------------------------
    # 按头文件名反查：把每个 .h 文件所在目录都加进 -I
    #
    # 前面几步只能覆盖"名字里带 include/inc 或平台名"的目录。
    # 但 MTK 的树里大量头文件和 .c 混放在一起（例如
    # drivers/power/supply/mediatek/battery/mtk_gauge_class.h），
    # 靠目录命名规则抓不到。这里直接扫全树建索引。
    #
    # 代价是 -I 数量暴涨，但 clang 对每个 -I 只是查一次目录，
    # 有页缓存的情况下开销可忽略；换来的是一次补齐。
    # ---------------------------------------------------------------------
    # 全树索引会把 -I 数量推到 5000 条，命令行长度约 594KB，
    # 超过 ARG_MAX（通常 128KB），make 会直接失败。
    # 改成只补"编译确实需要、但前面规则没覆盖到"的目录：
    #   在 drivers/include 下、且不在标准 include/ 体系里的头文件目录。
    # 这些是 MTK 把实现和头文件混放的地方。
    local extra_dirs=(
      "drivers/power/supply/mediatek/battery"
      "drivers/misc/mediatek/audio_ipi/common/framework"
      "drivers/devfreq/helio-dvfsrc-v3"
    )
    local ed=0
    for e in "${extra_dirs[@]}"; do
        if [[ -d "$KSRC/$e" ]]; then
            echo "-I\$(srctree)/$e" >> "$INC_LIST"
            ed=$((ed+1))
        fi
    done
    ok "补充混放目录 $ed 个"

    # ---------------------------------------------------------------------
    # 剔除其他平台的目录
    #
    # 自动扫描会把 mt6765/mt6768/mt6877 等十几个平台的头文件目录全收进来。
    # 它们里面有和 mt6853 同名的头文件（例如 mtk_cpufreq_config.h），
    # 谁排在 -I 前面就用谁，结果就是跨平台串味：
    #     从 mtk_eem_config.h 里看到 mt6765 的 enum mt_cpu_dvfs_id
    #     → redefinition of enumerator
    #
    # 只留 $plat，其余平台目录一律剔除。
    # ---------------------------------------------------------------------
    local before; before=$(wc -l < "$INC_LIST")
    grep -vE "/mt(6765|6768|6771|6779|6781|6785|6797|6799|6833|6873|6877|6885|6893|8183|8195|8167)(/|$)" \
        "$INC_LIST" > "$INC_LIST.tmp" || true
    mv "$INC_LIST.tmp" "$INC_LIST"
    local after; after=$(wc -l < "$INC_LIST")
    ok "剔除其他平台路径 $((before - after)) 条"

    # ---------------------------------------------------------------------
    # 剔除其它 Mali 版本
    #
    # gpu_mali 下同时存在 mali_bifrost/r18p0、mali_valhall/r25p0 ~ r32p1
    # 一大堆版本，各自都有 memory_group_manager.h 等同名头文件且内容不同。
    # 本平台用的是 CONFIG_MTK_GPU_VERSION="mali valhall r32p1"，
    # 其余版本必须从 -I 里剔除，否则会串到别的版本的结构体定义上：
    #     no member named 'mgm_update_gpu_pte' in
    #     'struct memory_group_manager_ops'
    # ---------------------------------------------------------------------
    local gpu_ver; gpu_ver=$(grep -E '^CONFIG_MTK_GPU_VERSION=' "$OBJ/.config" 2>/dev/null | sed 's/.*="\(.*\)"/\1/')
    local gpu_dir; gpu_dir=$(echo "$gpu_ver" | awk '{print $1"_"$2"/mali-"$3}')
    if [[ -n "$gpu_dir" ]]; then
        local gbefore; gbefore=$(wc -l < "$INC_LIST")
        grep -v "gpu_mali/" "$INC_LIST" > "$INC_LIST.tmp" || true
        mv "$INC_LIST.tmp" "$INC_LIST"
        # 只把选中的那个版本加回来
        find "$KSRC/drivers/misc/mediatek/gpu/gpu_mali/$gpu_dir" -name "*.h" -printf '%h\n' 2>/dev/null \
            | sort -u | sed 's|^|-I$(srctree)/|' | sed "s|$(dirname "$KSRC")/||" >> "$INC_LIST"
        local gafter; gafter=$(wc -l < "$INC_LIST")
        ok "GPU 版本 $gpu_dir：剔除其它版本 -I $((gbefore - gafter)) 条，加回 $(grep -c "gpu_mali" "$INC_LIST") 条"
    fi

    # ---------------------------------------------------------------------
    # 同名头文件版本选择
    #
    # upower_v1/ 和 upower_v2/ 都有 mtk_unified_power_data.h，
    # 但只有 v2 版本带 #if defined(CONFIG_MACH_MT6853) 分支。
    # 谁在 -I 前面就用谁 —— v1 排前面就会报
    #   use of undeclared identifier 'upower_tbl_l_MT6853'
    #
    # 规则：把 v1 从列表中删掉，避免它抢到查找。
    # dcm_v1 / 其它 _v1 目录同理，本平台用的是 v2 / 新版。
    # ---------------------------------------------------------------------
    local vbefore; vbefore=$(wc -l < "$INC_LIST")
    grep -vE "base/power/include/upower_v1" "$INC_LIST" > "$INC_LIST.tmp" || true
    mv "$INC_LIST.tmp" "$INC_LIST"
    ok "剔除 upower_v1（与 v2 同名冲突）$((vbefore - $(wc -l < "$INC_LIST"))) 条"

    # ---------------------------------------------------------------------
    # 提升 geniezone/public 的优先级
    #
    # kree/mem.h 有两份：
    #   mt-plat/trustzone/kree/mem.h      条件 = IN_HOUSE_TEE || TRUSTY
    #   geniezone/public/kree/mem.h       条件 = IN_HOUSE_TEE || ENABLE_GENIEZONE
    #
    # 本机是 CONFIG_MTK_ENABLE_GENIEZONE=y，只有后者成立。
    # 但 mt-plat/trustzone 在 -I 里排得更靠前，于是命中前者的空分支，
    # KREE_SESSION_HANDLE / KREE_SHAREDMEM_* / TZ_RESULT 全部未定义。
    #
    # 把一个路径提到列表最前面。
    # ---------------------------------------------------------------------
    local priority="drivers/misc/mediatek/geniezone/public"
    grep -v "\$(srctree)/$priority" "$INC_LIST" > "$INC_LIST.tmp" || true
    mv "$INC_LIST.tmp" "$INC_LIST"
    printf '%s\n' "-I\$(srctree)/$priority" | cat - "$INC_LIST" > "$INC_LIST.tmp"
    mv "$INC_LIST.tmp" "$INC_LIST"
    ok "提升 $priority 到 -I 首位（TEE 头文件冲突）"

    # 去重（保持顺序！sort -u 会打乱 -I 的优先级）
    awk '!seen[$0]++' "$INC_LIST" > "$INC_LIST.tmp"
    mv "$INC_LIST.tmp" "$INC_LIST"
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

    # out-of-tree 编译时 .config 在 $OBJ 里
    mkdir -p "$OBJ"
    [[ -f "$OBJ/.config" ]] || cp -f .config "$OBJ/.config" 2>/dev/null || \
        [[ -f .config ]] || die ".config 不存在"
    [[ -f "$INC_LIST" ]] || prepare

    # 把 include 路径展开成实际的 -I 参数
    local incflags=""
    while read -r p; do
        local real="${p#-I\$(srctree)/}"
        incflags+=" -I$KSRC/$real"
    done < "$INC_LIST"

    # 命令行长度检查：超过 100KB 就该报警，否则 make 会以
    # "argument list too long" 失败，而且错误信息很不直观。
    local len=${#incflags}
    if [[ $len -gt 102400 ]]; then
        err "include 路径展开后 $((len/1024)) KB，接近 ARG_MAX 上限，可能失败"
    fi

    # 必须用 out-of-tree（O=...）。
    #
    # scripts/Makefile.lib 里：
    #     __c_flags = $(if $(obj), $(call addtree,-I$(src)) -I$(obj)) ...
    # 只有 $(obj) 非空时才会把「源码目录自己」加进 -I。
    # in-tree 编译时 $(obj) 为空，于是大量 #include <同目录头文件.h>
    # 全部找不到（clk-mux.h / extcon_usb.h / phy-mtk.h ...）。
    # 原厂也是 O=out 的方式编译的。
    local args; mapfile -t args < <(make_args "$@" "O=$OBJ")
    mkdir -p "$OBJ"
    # geniezone/public 单独用 -include 强制前置到所有 include 之前。
    # KCFLAGS 里的 -I 会被 Kbuild 的 ccflags-y 排在后面，
    # 想让 kree/mem.h 命中 geniezone 版而不是 mt-plat/trustzone 版，
    # 必须保证它的搜索路径比后者先被查。
    local gz="-I$KSRC/drivers/misc/mediatek/geniezone/public"
    make "${args[@]}" KCFLAGS="$incflags" EXTRA_CFLAGS="$gz"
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