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
