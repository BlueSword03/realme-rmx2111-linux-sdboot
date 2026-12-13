#!/bin/bash
# One-shot installer for the GPU Phase 1 stack on RMX2111 / Debian 12 + Phosh.
# Usage: sudo bash gpu/install.sh [--from-dir DIR]
#   --from-dir DIR  directory that already holds the prebuilt binaries
#                   (libVkLayer_rmx_zink.so, libvulkan_malisx2.so, ...)
# Without --from-dir it builds the zink layer locally and downloads malisx2.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
FROM=
while [ $# -gt 0 ]; do
  case "$1" in
    --from-dir) FROM=$2; shift 2 ;;
    *) echo "unknown $1"; exit 2 ;;
  esac
done

say() { printf '\n\033[1;34m==> %s\033[0m\n' "$*"; }

say "1/7 udev rules for /dev/mali0 and /dev/ion"
install -m0644 "$HERE/config/udev/70-rmx-gpu.rules" /etc/udev/rules.d/70-rmx-gpu.rules
udevadm control --reload-rules
udevadm trigger --subsystem-match=misc --action=change
ls -l /dev/mali0 /dev/ion

say "2/7 directories"
install -d -m0755 /usr/local/lib /usr/local/share/vulkan/icd.d \
                   /usr/local/share/vulkan/implicit_layer.d /usr/local/share/rmx-gpu

say "3/7 rmx_zink_layer"
if [ -n "$FROM" ] && [ -f "$FROM/libVkLayer_rmx_zink.so" ]; then
  install -m0644 "$FROM/libVkLayer_rmx_zink.so" /usr/local/lib/
else
  ( cd "$HERE/rmx_zink_layer" && sh build.sh )
  install -m0644 "$HERE/rmx_zink_layer/libVkLayer_rmx_zink.so" /usr/local/lib/
fi
install -m0644 "$HERE/rmx_zink_layer/VkLayer_rmx_zink.json" \
        /usr/local/share/vulkan/implicit_layer.d/

say "4/7 malisx2 Vulkan driver"
if [ -n "$FROM" ] && [ -f "$FROM/libvulkan_malisx2.so" ]; then
  install -m0644 "$FROM/libvulkan_malisx2.so" /usr/local/lib/
else
  echo "  !! no --from-dir: fetch the malisx2 0.7.0 aarch64 package" >&2
  echo "     and pass --from-dir with libvulkan_malisx2.so" >&2
  exit 1
fi
# ICD manifest always comes from the repo (it pins /usr/local/lib).
install -m0644 "$HERE/config/icd/malisx2_icd.json" /usr/local/share/vulkan/icd.d/

say "5/7 zink-env.sh"
install -m0755 "$HERE/rmx_zink_layer/zink-env.sh" /usr/local/share/rmx-gpu/zink-env.sh

say "6/7 dma-buf sync-file shim (MTK 4.14 fd-leak fix)"
# Source only: build the .so here, never ship a prebuilt blob.  zink-env.sh
# adds it to LD_PRELOAD for the gles2 session only.
if [ -n "$FROM" ] && [ -f "$FROM/librmx_dmabuf_sync.so" ]; then
  install -m0644 "$FROM/librmx_dmabuf_sync.so" /usr/local/lib/
else
  ( cd "$HERE/zink_sync_shim" && sh build.sh )
  install -m0644 "$HERE/zink_sync_shim/librmx_dmabuf_sync.so" /usr/local/lib/
fi

say "7/7 verify"
export VK_ICD_FILENAMES=/usr/local/share/vulkan/icd.d/malisx2_icd.json
export VK_DRIVER_FILES=$VK_ICD_FILENAMES
export VK_LAYER_PATH=/usr/local/share/vulkan/implicit_layer.d
export VK_INSTANCE_LAYERS=VK_LAYER_RMX_zink_compat
vulkaninfo --summary 2>&1 | grep -E 'deviceName|driverInfo|VK_LAYER'
echo "done."
