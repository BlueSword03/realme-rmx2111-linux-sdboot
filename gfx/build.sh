#!/usr/bin/env bash
# 构建 tools/gfx 下的所有图形程序（静态 aarch64-musl，无运行时依赖）
#
# 用法:
#   bash tools/gfx/build.sh            全部构建到 tools/gfx/dist
#   bash tools/gfx/build.sh kms-display panel   只构建指定目标
#
# 为什么静态链接：LOS 的工具链把 musl libc 命名为 libc_musl.so，
# 而 Alpine 里叫 libc.musl-aarch64.so.1，动态链接会在设备上报
# "Error loading shared library libc_musl.so"。静态链接一次性绕开。
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
GFX="$REPO/gfx"
DIST="$GFX/dist"

CLANG="${CLANG:-/home/bluesword/android/lineage/prebuilts/clang/host/linux-x86/clang-r547379/bin/clang}"
SYSROOT="${SYSROOT:-/home/bluesword/android/lineage/prebuilts/build-tools/sysroots/aarch64-unknown-linux-musl}"
RT="${RT:-/home/bluesword/android/lineage/prebuilts/clang/host/linux-x86/clang-r547379/lib/clang/20/lib/linux/aarch64-unknown-linux-musl/lib/linux/libclang_rt.builtins-aarch64.a}"

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
die() { printf '  %sx%s %s\n' "$c_red" "$c_off" "$*" >&2; exit 1; }

[[ -x "$CLANG" ]] || die "找不到 clang: $CLANG"
[[ -d "$SYSROOT" ]] || die "找不到 sysroot: $SYSROOT"
[[ -f "$RT" ]] || die "找不到 compiler-rt: $RT"

mkdir -p "$DIST"

ALL=(kms-static kms-display panel statusd kmsctl tapd)
if [[ $# -gt 0 ]]; then TARGETS=("$@"); else TARGETS=("${ALL[@]}"); fi

fail=0
for t in "${TARGETS[@]}"; do
    src="$GFX/$t.c"
    [[ -f "$src" ]] || { printf '  %sskip%s %s (无源码)\n' "$c_red" "$c_off" "$t"; continue; }

    printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$t" "$c_off"
    if "$CLANG" --target=aarch64-linux-musl --sysroot="$SYSROOT" \
            -static -O2 -rtlib=compiler-rt --unwindlib=none \
            -o "$DIST/$t" "$src" "$RT" 2>"$DIST/.$t.log"; then
        # 只显示真正的警告，干掉无意义的噪声
        grep -E 'warning|error' "$DIST/.$t.log" 2>/dev/null | head -5
        printf '  %sv OK%s %s (%s bytes)\n' "$c_grn" "$c_off" "$DIST/$t" "$(stat -c%s "$DIST/$t")"
    else
        printf '  %sx FAIL%s\n' "$c_red" "$c_off"
        sed 's/^/      /' "$DIST/.$t.log" | head -20
        fail=1
    fi
    rm -f "$DIST/.$t.log"
done

echo
if [[ $fail -eq 0 ]]; then
    printf '%s全部构建成功%s -> %s\n' "$c_grn" "$c_off" "$DIST"
else
    printf '%s有目标构建失败%s\n' "$c_red" "$c_off"; exit 1
fi