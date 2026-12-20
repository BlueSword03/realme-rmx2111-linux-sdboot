#!/bin/sh
# Cross-compile 32-bit ARM Bionic librmx_vpud_props.so (zero sysroot/libc dependency).
set -eu
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$DIR/librmx_vpud_props.so}"
CLANG="${CLANG:-$HOME/android/lineage/prebuilts/clang/host/linux-x86/clang-r547379/bin/clang}"
LLD="${LLD:-$(dirname "$CLANG")/ld.lld}"
TMP_OBJ="$(mktemp /tmp/rmx_vpud_props.XXXXXX.o)"
trap 'rm -f "$TMP_OBJ"' EXIT
"$CLANG" --target=armv7a-linux-androideabi31 -fPIC -O2 -ffreestanding -c "$DIR/rmx_vpud_props.c" -o "$TMP_OBJ"
"$LLD" -shared -soname librmx_vpud_props.so "$TMP_OBJ" -o "$OUT"
echo "Built: $OUT"
