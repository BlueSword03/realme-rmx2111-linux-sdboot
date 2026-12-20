#!/bin/sh
# Build librmx_v4l2_ion.so on-device (aarch64 Debian 12) and optionally install.
set -eu
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$DIR/librmx_v4l2_ion.so}"
gcc -shared -fPIC -O3 -Wall -Wextra -o "$OUT" "$DIR/rmx_v4l2_ion.c" -ldl -lpthread
echo "Built: $OUT"
