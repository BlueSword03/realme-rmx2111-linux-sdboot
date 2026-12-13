# `librmx_dmabuf_sync.so` — MTK 4.14 dma-buf sync-file 缺口填充层

> 目标：RMX2111（MT6853）Debian 12 + Phosh / `phoc WLR_RENDERER=gles2` 下，
> Mesa 25.0.7 zink 每帧泄漏一个 dma-buf fd（`phoc` 53 → 1020，最终 `EMFILE`）。
> 本目录是**用户态**修复，不改内核、不改闭源 `libvulkan_malisx2.so`。

## 根因（精确到 Mesa 源码位置）

Mesa 25.0.7 的 zink 在导出 dma-buf 同步文件时走
`zink_screen_export_dmabuf_semaphore()`（`src/gallium/drivers/zink/zink_screen.c`）：

1. `vkGetMemoryFdKHR()` 拿到一个 dma-buf fd；
2. 调 `drmIoctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &export)`；
3. **成功路径**才 `close(fd)`；`drmIoctl` 返回错误时直接 `return`，**跳过了 `close(fd)`**。

MTK 4.14 内核（`4.14.186-by-sanba-coolapk@sanba #13`）没有实现通用 dma-buf
`DMA_BUF_IOCTL_EXPORT_SYNC_FILE`，`drmIoctl` 返回 `-1 / ENOTTY(25)`。
于是 **zink 每调用一次就漏掉一个 dma-buf fd**：

```text
# 修复前（无 shim）
phoc FD_START=53  ->  glmark2 完整跑完  ->  FD_AFTER_GLMARK=1020
随后 vkcube-wayland:
  MESA: error: ZINK: failed to dup dmabuf fd: Too many open files
  [EGL] eglCreateImageKHR failed
  vkcube-wayland: demo_create_surface: Assertion `!err' failed.
```

上游 Mesa 的修复就是在 `drmIoctl` 失败分支补一个 `close(fd)`；本机不能改
Debian 包里的 `libgallium-25.0.7.so`，所以用 `LD_PRELOAD` 把「这个 ioctl
不支持」这一事实对 Mesa 伪装成「内核说没有 sync file」，让它走**成功路径**，
从而由 Mesa 自己 `close(fd)`。

## 修复机制

`rmx_dmabuf_sync.c` 同时包装 `drmIoctl()` 和裸 `ioctl()`：

| 文件:行 | 作用 |
|---|---|
| `rmx_dmabuf_sync.c:49-57` | `RMX_NO_DMABUF_SYNC_SHIM=1` 时整个 shim 直通（可随时 A/B） |
| `rmx_dmabuf_sync.c:62-80` | `is_dmabuf_fd()`：`readlink(/proc/self/fd/N)` 必须是 `/dmabuf:` **且** `fstat` 的 `st_dev` 是 `0:10`（dma-buf anon inode），双重校验，绝不会误伤被复用的 fd 号 |
| `rmx_dmabuf_sync.c:94-113` | `emulate_missing_sync_file()`：只在 `request == DMA_BUF_IOCTL_EXPORT_SYNC_FILE`、`errno ∈ {ENOTTY, ENOSYS, EBADF}`、且目标 fd 确为 dma-buf 时，写 `export.fd = -1` 并返回「成功」 |
| `rmx_dmabuf_sync.c:115-127` | `drmIoctl()` 包装：先调真实符号（`dlsym(RTLD_NEXT, "drmIoctl")`），失败后再决定是否模拟 |
| `rmx_dmabuf_sync.c:129-155` | 裸 `ioctl()` 包装：覆盖不走 libdrm、直接 `ioctl()` 的调用者 |

关键安全性质：

- **shim 自己从不 `close()` 任何 fd**。fd 的生命周期完全留在 Mesa 手里，
  不存在「关掉一个已经被复用成别的资源的 fd 号」的竞态。
- 模拟成功时 `export.fd = -1`，Mesa 用它创建 sync file 会干净地失败
  （`DestroySemaphore`），**不改变渲染正确性**，只是不提供 GPU-CPU 同步文件。
- 只对 `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` 这一条 ioctl 生效；其它 ioctl、
  其它 fd 类型（socket/eventfd/dri/mali/ion…）完全直通。
- 内核将来实现了该 ioctl 时，真实调用成功，shim 不会介入，可原样保留。

## 构建 / 安装

```sh
# 手机本机（或 aarch64 交叉工具链）
cd gpu/zink_sync_shim && sh build.sh         # -> librmx_dmabuf_sync.so
# 仓库里不提交 .so；gpu/install.sh 会构建并安装到
#   /usr/local/lib/librmx_dmabuf_sync.so
```

`zink-env.sh`（`gpu/rmx_zink_layer/zink-env.sh` 与
`sdboot/debian_src/usr/local/share/rmx-gpu/zink-env.sh` 内容一致）在文件存在
且未设 `RMX_NO_DMABUF_SYNC_SHIM` 时把它加进 `LD_PRELOAD`。

## 实测（2026-12-13，内核 #13，`phoc gles2`）

| 阶段 | `/proc/$(pidof phoc)/fd` | 其中 `/dmabuf:` |
|---|---|---|
| 启动（shim 生效） | 50 | 8 |
| `glmark2-es2-wayland` 完整 27 场景跑完 | 55 | 12 |
| `vkcube-wayland` ×2（10 s each） | 57 | 14 |
| 空闲 5 s | 57 | 14 |
| 再跑 `vkcube-wayland` ×3（4 s each） | 61 → 61 → 61 | — |

- 修复前同一套流程：`53 → 1020`，随后 `vkcube-wayland` 必现
  `Too many open files`。
- 修复后 `vkcube-wayland` 连跑 5 次 `Too many open files` 计数 = 0，
  `phoc` 的 fd 在启动后一次性建立基线（50→61，来自长驻 client 的
  dma-buf 池），**不再随帧数增长**。
- `glmark2` / `vkcube` 日志中 `MESA: error` / `phoc-wlroots-CRITICAL` = 0，
  `dmesg` 无 `mali`/`ion`/`dmabuf` 报错。

## 调试开关

| 变量 | 效果 |
|---|---|
| `RMX_NO_DMABUF_SYNC_SHIM=1` | 禁用 shim（回到原始 Mesa 行为，用于复现泄漏） |
| `RMX_VK_LOG=1` | shim 每次命中打印 `[rmx-vk] dmabuf sync shim: EXPORT_SYNC_FILE unsupported (errno 25)...` |
