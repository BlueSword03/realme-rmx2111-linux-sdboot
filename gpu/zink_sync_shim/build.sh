#!/bin/sh
# Build librmx_dmabuf_sync.so (dma-buf sync-file shim) for aarch64 Debian.
set -e
CC=${CC:-${CROSS_COMPILE:+${CROSS_COMPILE}gcc}}
CC=${CC:-gcc}
OUT=${OUT:-librmx_dmabuf_sync.so}
echo "CC=$CC -> $OUT"
$CC -O2 -fPIC -shared -Wall -Wextra -Wno-unused-parameter \
    -Wl,-soname,librmx_dmabuf_sync.so \
    -o "$OUT" rmx_dmabuf_sync.c -ldl
echo "built: $(ls -l "$OUT")"
