# GPU Phase 1 验收工具

三个独立小程序，用来分层证明「GPU 真的在算、ION 真的零拷贝、画面真的上屏」。
全部只用系统自带头文件，无需外部依赖。

| 文件 | 证明什么 | 编译 |
|---|---|---|
| `ion_test.c` | MTK `/dev/ion` 的 `MULTIMEDIA(1<<10)` / `SYSTEM(1<<0)` 两个 heap 都能 `ALLOC→SHARE→mmap→memset` | `gcc -O2 -o ion_test ion_test.c` |
| `ion_vk_roundtrip.c` | Vulkan 导出内存经 `rmx_zink_layer` 落到 ION，`vkGetMemoryFdKHR(DMA_BUF)` 拿到的 fd 再 import 回第二个 `VkDeviceMemory`，两个 buffer **共享同一物理页**（零拷贝） | `gcc -O2 -o ion_vk ion_vk_roundtrip.c -lvulkan` |
| `gpu_3d_onscreen.c` | 在 zink 上渲染带光照的旋转立方体，`glReadPixels` 到 `wl_shm`，作为真实 `xdg_toplevel` 提交给当前 Phosh 合成器 —— **屏幕上能看见** | 见下方命令 |

## 编译 `gpu_3d_onscreen`

```bash
wayland-scanner client-header \
  /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml /tmp/xdg-shell-client-protocol.h
wayland-scanner private-code \
  /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml /tmp/xdg-shell-protocol.c
gcc -O2 -o gpu_3d_onscreen gpu_3d_onscreen.c /tmp/xdg-shell-protocol.c \
    -I/tmp -lwayland-client -lEGL -lGLESv2 -lm
```

## 运行

```bash
# 需要以桌面用户身份运行（要连 /run/user/1000/wayland-0）
. /usr/local/share/rmx-gpu/zink-env.sh
export XDG_RUNTIME_DIR=/run/user/1000
export WAYLAND_DISPLAY=wayland-0

./ion_test
./ion_vk
./gpu_3d_onscreen 600 5      # 600 帧，末帧停留 5 秒便于 grim 截图
grim /tmp/gpu3d.png
```

`gpu_3d_onscreen` 会打印 `GL_VENDOR` / `GL_RENDERER` / `GL_VERSION`、
FBO 完整性、实测 FPS、`GL_ERROR` 以及非背景像素比例。**必须看到
`GL_RENDERER = zink (Mali-G57)`**；若是 `llvmpipe` 说明 Zink 没生效。

## 已知限制

`gpu_3d_onscreen` 走 `wl_shm` 提交，不是 `VK_KHR_wayland_surface` 的 dmabuf
零拷贝上屏。原因是本机当前没有可用 render node，且运行中的 `phoc` 是
`WLR_RENDERER=pixman`，不提供 `zwp_linux_dmabuf_v1`（详见 `../README.md`
的「阻塞点」）。这条路径证明的是 **GPU 光栅化 + 屏幕上屏**，不是
**dmabuf 直通合成**。

## Phase 2 截图（`phase2/`）

| 文件 | 内容 |
|---|---|
| `phase2/p2_baseline_pixman.png` | `pixman` 基线桌面（1080×2400） |
| `phase2/p2_gles2_desktop.png` | `phoc` 以 `WLR_RENDERER=gles2` 运行时的真实桌面 |
| `phase2/p2_gles2_nomod.png` | 追加 `WLR_DRM_NO_MODIFIERS=1` 后的 `gles2` 桌面 |
| `phase2/p2_vkcube_gles2.png` | `gles2` 会话下 `vkcube-wayland` 上屏（fd 修复后） |
| `phase2/p2_settings_graphics.png` | 设置 → 关于 → Graphics 显示 `zink Vulkan 1.3(Mali-G57 ...)` |
| `phase2/p2_settings_graphics_software.png` | 对照：会话缺 zink 环境时显示 `Software Rendering` |
| `phase2/p2_settings_pixman.png` | 收尾 `pixman` 桌面下的 About 页（`Software Rendering`，符合预期） |
| `phase2/p2_final_run.log` | 最终一轮 fd / glmark2 / vkcube 原始日志 |
| `phase2/p2_final_pixman_desktop.png` | 收尾时恢复的安全 `pixman` 桌面 |

说明见 [`../README.md`](../README.md) §6。
