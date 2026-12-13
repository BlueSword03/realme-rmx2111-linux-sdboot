#!/bin/sh
# Mesa Zink on malisx2 (Mali-G57) + MTK ION dma-buf — runtime environment.
#
# Opt-in: the desktop still starts phoc with WLR_RENDERER=pixman (Phase 1).
# Source this in a shell / app launcher to run a program on the GPU:
#     . /usr/local/share/rmx-gpu/zink-env.sh
#     glmark2-es2-wayland   # or any GL/GLES client
#
# Mesa version: Debian 12 bookworm-backports 25.0.7（>= 24.0 即可修掉 22.3.6
# zink 在 Wayland EGL window surface 的 eglMakeCurrent 空指针 SIGSEGV）。
# 若需要完全隔离的源码编译版（/opt/mesa-zink，见 gpu/mesa/build-mesa-zink.sh），
# 这样切过去，系统 Mesa 一个字节都不动：
#     RMX_MESA_PREFIX=/opt/mesa-zink . /usr/local/share/rmx-gpu/zink-env.sh
#
# Prerequisites: /usr/local/lib/libvulkan_malisx2.so, the malisx2 ICD json,
# /usr/local/lib/libVkLayer_rmx_zink.so and its implicit_layer.d manifest.
export VK_ICD_FILENAMES=/usr/local/share/vulkan/icd.d/malisx2_icd.json
export VK_DRIVER_FILES=/usr/local/share/vulkan/icd.d/malisx2_icd.json
export VK_LAYER_PATH=/usr/local/share/vulkan/implicit_layer.d
export VK_INSTANCE_LAYERS=${VK_INSTANCE_LAYERS:-VK_LAYER_RMX_zink_compat}
export RMX_HIDE_EXTS=${RMX_HIDE_EXTS:-VK_KHR_dynamic_rendering}
export RMX_EXPORT_MIN=${RMX_EXPORT_MIN:-0}
export MESA_LOADER_DRIVER_OVERRIDE=zink
export GALLIUM_DRIVER=zink

# ---- dma-buf sync-file shim (MTK 4.14) --------------------------------
# Mesa 25.0.7 zink calls DMA_BUF_IOCTL_EXPORT_SYNC_FILE and returns early
# WITHOUT close(fd) when the kernel answers ENOTTY; this 4.14 mtk kernel
# does not implement that ioctl, so every frame leaks one dma-buf fd in the
# compositor (53 -> 1020, EMFILE).  The shim (gpu/zink_sync_shim/) makes
# that specific ioctl report "no sync file" so Mesa follows its success
# path and closes the fd.  It only touches dma-buf fds whose sync-file
# ioctl the kernel really does not implement; disable with
# RMX_NO_DMABUF_SYNC_SHIM=1 or by unsetting LD_PRELOAD.
if [ -r /usr/local/lib/librmx_dmabuf_sync.so ] && [ -z "${RMX_NO_DMABUF_SYNC_SHIM:-}" ]; then
    case "${LD_PRELOAD:-}" in
        *librmx_dmabuf_sync.so*) ;;
        "") export LD_PRELOAD=/usr/local/lib/librmx_dmabuf_sync.so ;;
        *)  export LD_PRELOAD=/usr/local/lib/librmx_dmabuf_sync.so:$LD_PRELOAD ;;
    esac
fi

# 可选：隔离前缀 Mesa（/opt/mesa-zink）。不设则用系统 backports 版。
if [ -n "${RMX_MESA_PREFIX:-}" ]; then
    _rmx_mp=$RMX_MESA_PREFIX
    export LD_LIBRARY_PATH=$_rmx_mp/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
    export LIBGL_DRIVERS_PATH=$_rmx_mp/lib/dri
    export GBM_BACKENDS_PATH=$_rmx_mp/lib/gbm
    export __EGL_VENDOR_LIBRARY_FILENAMES=$_rmx_mp/share/glvnd/egl_vendor.d/50_mesa.json
    unset _rmx_mp
fi
