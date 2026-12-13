# rmx_zink_layer — Mesa Zink 兼容层（Mali-G57 / MTK ION）

`libVkLayer_rmx_zink.so`，70 KB，纯 C，只依赖 `libc` + `libpthread`，
最低符号版本 `GLIBC_2.17`，可原生跑在 Debian 12 glibc 2.36 上。

## 它解决什么

Zink（GL/GLES → Vulkan）在 `malisx2` 上跑不动，有四个独立问题，这一层逐个处理。
下文的 `malisx2` 侧限制（缺 4 个核心化扩展、无 dma-buf export ioctl、
`OPAQUE_FD` 导出不干净）**在 Mesa 25.0.7 下依旧存在，因此层仍然必需**；
唯一随 Mesa 升级而变化的是第 2 条：Mesa 24+ 已能正确处理 dynamic rendering
（实测开/关后帧缓冲哈希完全一致），默认隐藏它只作为保守保留。

1. **补扩展名**：Zink 要求 `VK_KHR_imageless_framebuffer` /
   `VK_KHR_descriptor_update_template` / `VK_KHR_maintenance2` /
   `VK_KHR_maintenance3`（Vulkan 1.1/1.2 已核心化），`malisx2` 枚举里没有。
   层在 `vkEnumerateDeviceExtensionProperties` 里补上，并把 `*KHR` 入口别名到
   核心入口。
2. **隐藏扩展**：`RMX_HIDE_EXTS`（默认 `VK_KHR_dynamic_rendering`）——
   Mesa 22.3 Zink 在 `malisx2` 上走 dynamic rendering 会画错，经典
   `VkRenderPass` 路径像素级正确。**Mesa 24/25 已无此问题**（`RMX_HIDE_EXTS=`
   实测像素与经典路径完全一致），默认值保留仅为兼容旧栈；
   若某个应用遇到 dynamic rendering 相关问题，仍可用它一键关掉。
3. **ION dma-buf 零拷贝**：MTK 4.14 `mali_kbase` 没有 dma-buf export ioctl，且
   **只接受 `/dev/ion` 导出的 dma-buf**。层在 `vkAllocateMemory` 检测到
   `VkExportMemoryAllocateInfo` 时，自己 `ION_IOC_ALLOC` + `ION_IOC_SHARE` 拿
   fd，再用 `VkImportMemoryFdInfoKHR` 交给驱动。
4. **handle 类型映射**：`vkGetMemoryFdKHR` 把 `OPAQUE_FD(0x1)` 映射成
   `DMA_BUF(0x200)`，让 Mesa 的导出路径干净返回。

线程安全：`pNext` 链在**栈上**重建，从不改写调用者的结构体；ION fd 用
`pthread_mutex` 保护。

## 编译

```bash
# 手机本地
cd gpu/rmx_zink_layer && sh build.sh

# 或宿主机交叉编译
CROSS_COMPILE=aarch64-linux-gnu- sh build.sh
```

`exports.map` 只导出 `rmx_GetInstanceProcAddr` / `rmx_GetDeviceProcAddr`
两个符号。

## 安装

```bash
sudo install -d /usr/local/lib /usr/local/share/vulkan/implicit_layer.d
sudo install -m0644 libVkLayer_rmx_zink.so /usr/local/lib/
sudo install -m0644 VkLayer_rmx_zink.json /usr/local/share/vulkan/implicit_layer.d/
```

`VkLayer_rmx_zink.json` 里的 `library_path` 是**绝对路径**
`/usr/local/lib/libVkLayer_rmx_zink.so`；如果你装到别处，记得同步改。

## 使用

```bash
. /usr/local/share/rmx-gpu/zink-env.sh     # 见同目录 zink-env.sh
eglinfo -B | grep -i renderer               # 期望 zink Vulkan 1.3(Mali-G57 ...)

# 若要用源码编译到隔离前缀的 Mesa（/opt/mesa-zink）：
RMX_MESA_PREFIX=/opt/mesa-zink . /usr/local/share/rmx-gpu/zink-env.sh
```

> 本层对 **Mesa 22.3 / 24.3 / 25.0 均无需改源码**：Mesa 25.0.7 实测
> 4 个补名扩展仍被 Zink 请求、ION 导出/导入与 `OPAQUE_FD→DMA_BUF` 映射仍生效。
> 详见 [`../mesa/README.md`](../mesa/README.md) 第 5 节。

调试日志：`RMX_VK_LOG=1`（每条导出分配 / `vkGetMemoryFdKHR` 都打印）。
环境开关：

| 变量 | 默认 | 作用 |
|---|---|---|
| `RMX_HIDE_EXTS` | `VK_KHR_dynamic_rendering` | 逗号分隔要隐藏的扩展名 |
| `RMX_ION_HEAPS` | 自动 `1<<10` → `1<<0` | 覆盖 ION heap mask |
| `RMX_EXPORT_DED` | 空 | 设为 `native` 时专用分配走驱动原生路径 |
| `DISABLE_RMX_ZINK_LAYER` | — | 设 `1` 禁用本层（manifest 的 `disable_environment`）|
| `RMX_MESA_PREFIX` | 空 | （由 `zink-env.sh` 读取）设为 `/opt/mesa-zink` 时改用隔离前缀 Mesa |

---

## Phase 2 新增能力（2026-12-13，与内核 `#13` 配套）

内核 `#13`（补丁 `#10`，cmdline `rmx_drm_render=1`）出现
`/dev/dri/renderD128` 之后，`libVkLayer_rmx_zink.so` 又补了四处**实测必需**的
逻辑。它们全部默认安全：不改行为除非对应条件成立。

### 1. `VK_EXT_physical_device_drm`（默认生效）

Mesa zink 的 `choose_pdev()` → `zink_get_display_device()` 只接受
`VkPhysicalDeviceDrmPropertiesEXT.renderMajor/renderMinor` 与 render node 的
`dev_t` 相等的物理设备。`malisx2` 从不填这个结构，于是链上返回全 0，zink
在任何平台上都直接报 **`MESA: error: ZINK: failed to choose pdev`**
（这正是原来 `eglinfo -B` 只能拿到 `kms_swrast` 的原因）。

层现在在 `vkGetPhysicalDeviceProperties2` 里，仅当驱动把该结构留成 0 时，
用 `/dev/dri/{card,renderD}*` 的 `stat()` 结果补齐（实测输出
`render=226/128 primary=226/0`），并补上扩展名
`VK_EXT_physical_device_drm`。

### 2. 补 `VK_EXT_queue_family_foreign` 扩展名

Mesa 用 `have_EXT_queue_family_foreign` 决定 `pipe_screen::caps.dmabuf`
是否有 `DRM_PRIME_CAP_IMPORT`；缺了它 `egl_dri2` 不导出
`EGL_EXT_image_dma_buf_import`，wlroots 的 gles2 渲染器会在
`render/gles2/renderer.c:744` 直接 `EGL_EXT_image_dma_buf_import not supported`。
层把它加进补名列表（本机实测该扩展名确实缺失）。

### 3. import 路径剥离 `VkExportMemoryAllocateInfo`（默认生效）

Mesa/zink 在「导入一个还要再导出的 dma-buf」时会把
`VkImportMemoryFdInfoKHR` 和 `VkExportMemoryAllocateInfo` 放进同一条 pNext 链。
`malisx2` 对这种组合返回 `VK_ERROR_INVALID_EXTERNAL_HANDLE`(-1000072003)。
层重建链时丢掉 export 节点、逐字段 `memcpy` 完整结构体（**注意**：早期实现
只拷了 `VkBaseInStructure` 的 16 字节，导致 `VkImportMemoryFdInfoKHR` 的
`handleType/fd` 被截断，表现为 import 仍然失败——已修正为 128 字节 cell）。

配合 `vkGetMemoryFdKHR` 的 re-export 兜底（`dup()` 原始 fd）与
`vkFreeMemory` 回收钩子，构成一条完整但**仍不完备**的 import/re-export 路径。

### 4. `RMX_SPOOF_DRIVER_ID=turnip`（opt-in，不默认启用）

zink 的 `zink_resource_from_handle()` 只允许白名单里的 VkDriverId 做
`DRM_FORMAT_MOD_INVALID <-> LINEAR` 互换；`ARM_PROPRIETARY` 不在其中。
设 `RMX_SPOOF_DRIVER_ID=turnip` 时层把
`VkPhysicalDeviceDriverProperties.driverID` 报成
`VK_DRIVER_ID_MESA_TURNIP(18)`（实测 `driverID=18`）。**仅为排查此问题保留**；
日常请用 `phoc` 侧的 `WLR_DRM_NO_MODIFIERS=1`（见 `../README.md` §6.2），
不要在服务里长期开启。

### 已知剩余阻塞

`malisx2` 在 import→re-export 路径上每取一次 fd 都会多留一个 fd，
`vkFreeMemory` 只能关掉本层自己 `dup()` 的那一份，关不掉驱动内部的。
`phoc` 跑完一次 `glmark2-es2-wayland` 后 fd 从 53 涨到 1020，
接着 `vkcube-wayland` 必然 `Too many open files`。这是驱动侧问题，
详见 `../README.md` §6.4。
