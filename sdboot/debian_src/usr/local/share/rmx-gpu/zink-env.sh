#!/bin/sh
# Mesa Zink on malisx2 (Mali-G57) + MTK ION dma-buf — runtime environment.
#
# Opt-in: the desktop still starts phoc with WLR_RENDERER=pixman (Phase 1).
# Source this in a shell / app launcher to run a program on the GPU:
#     . /usr/local/share/rmx-gpu/zink-env.sh
#     glmark2-es2-wayland   # or any GL/GLES client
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
