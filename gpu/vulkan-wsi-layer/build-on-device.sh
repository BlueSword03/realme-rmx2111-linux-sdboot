#!/bin/bash
# Build the MTK-ION port of Arm's vulkan-wsi-layer *on the phone* (or any aarch64
# Debian 12 box) and install it system-wide under /usr/local.
#
#   sudo bash build-on-device.sh [--srcdir DIR] [--headers DIR] [--prefix /usr/local]
#
# Requirements (Debian 12 arm64):
#   apt-get install -y --no-install-recommends \
#     git cmake ninja-build g++ make pkg-config libvulkan-dev \
#     libwayland-dev wayland-protocols libdrm-dev
#
# Debian's libvulkan-dev is 1.3.239 headers, but this vulkan-wsi-layer snapshot
# targets Vulkan headers 1.4.356 (VK_EXT_present_timing).  We therefore build
# against the matching Khronos headers, fetched once into /opt/Vulkan-Headers.
set -euo pipefail

SRC=.
HDR=/opt/Vulkan-Headers/include
PREFIX=/usr/local
while [ $# -gt 0 ]; do
  case "$1" in
    --srcdir) SRC=$2; shift 2 ;;
    --headers) HDR=$2; shift 2 ;;
    --prefix) PREFIX=$2; shift 2 ;;
    *) echo "unknown $1"; exit 2 ;;
  esac
done

if [ ! -f "$HDR/vulkan/vulkan_core.h" ]; then
  echo ">> fetching Vulkan-Headers 1.4.357 (provides VK_EXT_present_timing)"
  tmp=$(mktemp -d)
  git clone --depth 1 --branch vulkan-sdk-1.4.357.0 \
      https://github.com/KhronosGroup/Vulkan-Headers.git "$tmp/Vulkan-Headers"
  mkdir -p "$(dirname "$HDR")"
  rm -rf "$(dirname "$HDR")/Vulkan-Headers"
  cp -a "$tmp/Vulkan-Headers" "$(dirname "$HDR")/"
  rm -rf "$tmp"
fi
grep -m1 'VK_HEADER_VERSION ' "$HDR/vulkan/vulkan_core.h"

BUILD=$(mktemp -d)
trap 'rm -rf "$BUILD"' EXIT
# Phase 2 patches (kept in this repo, applied on top of the pinned upstream
# commit 56e7a91f04f4e922a7869119b256770a07524518):
#   0001  allocator: /dev/dma_heap -> MTK /dev/ion
#   0002  wayland surface: zwp_linux_explicit_synchronization_v1 is optional,
#         and DRM_FORMAT_MOD_INVALID is normalised to LINEAR so malisx2 can
#         actually enumerate surface formats.
PATCH_DIR="$(cd "$(dirname "$0")/../patches" && pwd)"
for p in 0001-wsialloc-use-mtk-ion-dma-buf-heaps.patch \
         0002-wayland-wsi-optional-explicit-sync-and-linear-modifier.patch; do
  if [ -f "$PATCH_DIR/$p" ]; then
    if git -C "$SRC" apply --check "$PATCH_DIR/$p" 2>/dev/null; then
      git -C "$SRC" apply "$PATCH_DIR/$p" && echo ">> applied $p"
    else
      git -C "$SRC" apply --reverse --check "$PATCH_DIR/$p" 2>/dev/null \
        && echo ">> $p already applied" \
        || { echo ">> ERROR: cannot apply $p" >&2; exit 1; }
    fi
  fi
done

cmake -S "$SRC" -B "$BUILD" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PREFIX" \
  -DVULKAN_CXX_INCLUDE="$HDR" \
  -DBUILD_WSI_WAYLAND=ON \
  -DBUILD_WSI_HEADLESS=OFF \
  -DBUILD_WSI_DISPLAY=OFF \
  -DBUILD_WSI_DISPLAY_SUPPORT_FORMAT_MODIFIERS=OFF \
  -DSELECT_EXTERNAL_ALLOCATOR=dma_buf_heaps \
  -DKERNEL_HEADER_DIR=/usr/include \
  -DWSIALLOC_MEMORY_HEAP_NAME=linux,cma \
  -DCMAKE_C_FLAGS="-Wno-error=maybe-uninitialized"
cmake --build "$BUILD" -j"$(nproc)"

# Upstream has no install() rules: stage the two artefacts by hand.
install -d -m0755 "$PREFIX/lib" "$PREFIX/share/vulkan/implicit_layer.d"
install -m0644 "$BUILD/libVkLayer_window_system_integration.so" "$PREFIX/lib/"
install -m0644 "$BUILD/VkLayer_window_system_integration.json" \
        "$PREFIX/share/vulkan/implicit_layer.d/"

# The generated manifest uses a relative library_path, which only resolves when
# the layer sits next to the manifest.  Pin it to the absolute install path and
# drop the extension entries that predate this Vulkan loader (1.3.239).
python3 - "$PREFIX/share/vulkan/implicit_layer.d/VkLayer_window_system_integration.json" <<'PY'
import json, sys
p = sys.argv[1]
d = json.load(open(p))
l = d["layer"]
l["library_path"] = "/usr/local/lib/libVkLayer_window_system_integration.so"
keep = {"VK_KHR_wayland_surface", "VK_KHR_surface", "VK_KHR_get_surface_capabilities2"}
l["instance_extensions"] = [e for e in l["instance_extensions"] if e["name"] in keep]
drop = {"VK_KHR_present_id2", "VK_KHR_present_wait2",
        "VK_EXT_present_mode_fifo_latest_ready",
        "VK_KHR_present_mode_fifo_latest_ready", "VK_EXT_present_timing"}
l["device_extensions"] = [e for e in l["device_extensions"] if e["name"] not in drop]
json.dump(d, open(p, "w"), indent=4)
print("patched", p)
PY
echo ">> installed:"
ls -l "$PREFIX/lib/libVkLayer_window_system_integration.so" \
      "$PREFIX/share/vulkan/implicit_layer.d/VkLayer_window_system_integration.json"
