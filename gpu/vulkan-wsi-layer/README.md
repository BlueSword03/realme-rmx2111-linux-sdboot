# vulkan-wsi-layer (MTK ION 版) — 拉取、打补丁、编译、安装

上游：Arm `Vulkan-WSI-Layer`（GitLab `arm/khronos/vulkan-wsi-layer`，MIT）。
它提供 **`VK_KHR_wayland_surface` + `VK_KHR_swapchain`**，让没有原生 Wayland WSI 的
Vulkan 驱动（本机的 `malisx2`）也能把 swapchain image 交给合成器。

本目录**不含**上游源码树，只保留：

| 文件 | 说明 |
|---|---|
| `build-on-device.sh` | 手机端一键拉头文件 + cmake/ninja 编译 + 安装 + 修 manifest |
| `../patches/0001-wsialloc-use-mtk-ion-dma-buf-heaps.patch` | 把 `util/wsialloc/wsialloc_dma_buf_heaps.c` 从 Linux 5.6+ `/dev/dma_heap` 改成 MTK 4.14 `/dev/ion` |

## 为什么必须改 wsialloc

上游默认用 `/dev/dma_heap/linux,cma`（`DMA_HEAP_IOCTL_ALLOC`）。本机 4.14 内核
**没有 dma-heap**，只有 MTK 私有 `/dev/ion`，且 `mali_kbase` 只接受 ION 导出的
dma-buf（见 `HARDWARE_MATRIX.md`：`ion_import_dma_buf: can not import dmabuf from
another exporter`）。补丁把分配后端换成 `ION_IOC_ALLOC` + `ION_IOC_SHARE`，
优先 `ION_HEAP_TYPE_MULTIMEDIA`（`1<<10`），回退 `ION_HEAP_TYPE_SYSTEM`（`1<<0`）。

## 完整步骤

```bash
# 0) 依赖（手机 Debian 12 arm64，可联网）
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  git cmake ninja-build g++ make pkg-config libvulkan-dev \
  libwayland-dev wayland-protocols libdrm-dev

# 1) 拉上游（固定在验证过的提交）
#    上游托管在 freedesktop GitLab；GitHub 的 ARM-software 镜像不保证存在
git clone https://gitlab.freedesktop.org/mesa/vulkan-wsi-layer.git
cd vulkan-wsi-layer
git checkout 56e7a91f04f4e922a7869119b256770a07524518   # 验证基线

# 2) 打 MTK ION 补丁
git apply /path/to/linux_port-sdboot/gpu/patches/0001-wsialloc-use-mtk-ion-dma-buf-heaps.patch

# 3) 编译并安装到 /usr/local
sudo bash /path/to/linux_port-sdboot/gpu/vulkan-wsi-layer/build-on-device.sh --srcdir .
```

`build-on-device.sh` 会：

1. 若 `/opt/Vulkan-Headers/include/vulkan/vulkan_core.h` 不存在，克隆
   `KhronosGroup/Vulkan-Headers` `vulkan-sdk-1.4.357.0`（Debian 自带 1.3.239
   头文件缺 `VK_EXT_present_timing` 类型，会编译失败）；
2. `cmake -DBUILD_WSI_WAYLAND=ON -DSELECT_EXTERNAL_ALLOCATOR=dma_buf_heaps
   -DKERNEL_HEADER_DIR=/usr/include`；
3. 上游**没有 `install()` 规则**，脚本手工把
   `libVkLayer_window_system_integration.so` 装到 `/usr/local/lib/`，
   `VkLayer_window_system_integration.json` 装到
   `/usr/local/share/vulkan/implicit_layer.d/`；
4. 修正 manifest 的 `library_path`（上游生成的是 `./lib...so` 相对路径，只有
   和 .so 同目录才解析得到）并裁掉本机 1.3.239 loader 不认识的扩展名。

## 已知适配坑（均为实测）

| 现象 | 根因 | 处理 |
|---|---|---|
| `BUILD_WSI_HEADLESS=ON` 编译失败：`VkPresentStageFlagsEXT` 未声明 | 1.3.239 头文件缺 present-timing 类型 | 用 1.4.357 头文件；或直接 `-DBUILD_WSI_HEADLESS=OFF` |
| `wsialloc_helpers.c: 'local_strides[0]' may be used uninitialized` 被 `-Werror` 拦下 | gcc 12 对上游代码的误报 | `-DCMAKE_C_FLAGS=-Wno-error=maybe-uninitialized` |
| `vkCreateWaylandSurfaceKHR` 返回 `VK_ERROR_OUT_OF_HOST_MEMORY` | 合成器未提供 `zwp_linux_dmabuf_v1`（本机 `WLR_RENDERER=pixman`） | 见下节；需 Phase 2 切 GLES2 合成器 |

## 验证

```bash
export VK_ICD_FILENAMES=/usr/local/share/vulkan/icd.d/malisx2_icd.json
export VK_DRIVER_FILES=$VK_ICD_FILENAMES
export VK_LAYER_PATH=/usr/local/share/vulkan/implicit_layer.d
export VK_INSTANCE_LAYERS=VK_LAYER_window_system_integration
vulkaninfo 2>&1 | grep -E 'VK_KHR_wayland_surface|VK_KHR_swapchain'
```

实测输出（2026-12-13，RMX2111）：

```text
	VK_KHR_wayland_surface                 : extension revision 6
	VK_KHR_swapchain                       : extension revision 70
```

> ⚠️ 扩展**已正确暴露**，但 `vkCreateWaylandSurfaceKHR` 在本机当前 Phosh 会话下
> 仍会失败：`phoc` 以 `WLR_RENDERER=pixman` 运行，Wayland registry 里没有
> `zwp_linux_dmabuf_v1`，WSI layer 在 `wsi/wayland/surface.cpp:261` 直接返回
> `VK_ERROR_OUT_OF_HOST_MEMORY`。这属于 Phase 2（合成器切 GLES2）的前置条件，
> 详见仓库 `gpu/README.md` 的「阻塞点」一节。
