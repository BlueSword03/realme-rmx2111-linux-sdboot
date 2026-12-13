#!/bin/sh
# Build libVkLayer_rmx_zink.so for aarch64 Debian/glibc from source.
#
# The layer itself only needs libc + pthreads and dlopen()s nothing: it is a
# pure Vulkan layer that wraps the next driver's vkAllocateMemory /
# vkGetMemoryFdKHR.  It is therefore ABI-neutral apart from the Vulkan loader
# entry point naming (see VkLayer_rmx_zink.json).
#
# Cross build on an x86_64 host with the aarch64 Debian cross toolchain:
#   aarch64-linux-gnu-gcc -O2 -fPIC -shared -Wl,-soname,libVkLayer_rmx_zink.so \
#       -o libVkLayer_rmx_zink.so rmx_zink_layer.c -lpthread
#
# Native build (on the phone, needs gcc):
#   sh build.sh && sudo install -m0644 libVkLayer_rmx_zink.so /usr/local/lib/
#
# Symbol hygiene: only rmx_GetInstanceProcAddr / rmx_GetDeviceProcAddr are
# exported (the manifest maps vkGetInstanceProcAddr / vkGetDeviceProcAddr to
# them).  Minimum glibc symbol version referenced is GLIBC_2.17, which is what
# Debian 12 bookworm aarch64 provides (glibc 2.36).
set -e
CC=${CC:-${CROSS_COMPILE:+${CROSS_COMPILE}gcc}}
CC=${CC:-gcc}
OUT=${OUT:-libVkLayer_rmx_zink.so}
echo "CC=$CC -> $OUT"
$CC -O2 -fPIC -shared -Wall -Wextra -Wno-unused-parameter \
    -Wl,-soname,libVkLayer_rmx_zink.so -Wl,--version-script=exports.map \
    -o "$OUT" rmx_zink_layer.c -lpthread
echo "built: $(ls -l "$OUT")"
