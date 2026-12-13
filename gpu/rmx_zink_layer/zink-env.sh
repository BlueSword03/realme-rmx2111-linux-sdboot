#!/bin/sh
# Env for Mesa Zink on malisx2 (Mali-G57) + MTK ION dma-buf, installed layout.
# Source this: . /usr/local/share/rmx-gpu/zink-env.sh
export VK_ICD_FILENAMES=/usr/local/share/vulkan/icd.d/malisx2_icd.json
export VK_DRIVER_FILES=/usr/local/share/vulkan/icd.d/malisx2_icd.json
export VK_LAYER_PATH=/usr/local/share/vulkan/implicit_layer.d
export VK_INSTANCE_LAYERS=VK_LAYER_RMX_zink_compat
export RMX_HIDE_EXTS=${RMX_HIDE_EXTS:-VK_KHR_dynamic_rendering}
export RMX_EXPORT_MIN=${RMX_EXPORT_MIN:-0}
export MESA_LOADER_DRIVER_OVERRIDE=zink
export GALLIUM_DRIVER=zink
