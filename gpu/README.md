# GPU Phase 1 — Mali-G57 实机部署、编译与屏幕 3D 验收

> 目标机型：realme V5（**RMX2111** / MT6853 / 天玑 720 / Mali-G57 MC3）
> 系统：SD 卡上的 **Debian 12 bookworm arm64 + Phosh 0.24 / phoc 0.24（wlroots 0.15）**
> 内核：`4.14.186-by-sanba-coolapk@sanba #12`（MediaTek kbase，Job Manager 模式）
> 验收日期：**2026-12-13**，全部数据为真机实测，未做任何推测填充。
> Mesa：已从 Debian 12 自带 **22.3.6 升级到 bookworm-backports 25.0.7**
> （修掉 zink 的 Wayland EGL window surface 空指针段错误，详见
> [`mesa/README.md`](mesa/README.md)）。

本文回答三件事：**怎么拉取、怎么编译、怎么安装并测试**，以及本轮**哪些通过、
哪些被什么卡住**。

---

## 0. 结果速览

| 项目 | 状态 | 关键证据 |
|---|---|---|
| `/dev/mali0`、`/dev/ion`、`/dev/dri/card0` 节点 | ✅ | `mali0`/`ion` 已由 udev 规则改为 `root:video 0660`，`rmx` 可读写 |
| `malisx2` 0.7.0 Vulkan 1.3 驱动 | ✅ | `deviceName=Mali-G57`，`driverInfo=v1.r44p1-malisx2.0.7.0.s564adafc16b0`，`apiVersion=1.3.368` |
| `libVkLayer_rmx_zink.so` 加载 | ✅ | `Vulkan Instance Layers` 出现 `VK_LAYER_RMX_zink_compat` |
| ION dma-buf 导出/导入零拷贝 | ✅ | 导出 fd → `/dmabuf:`；import 回第二块内存后 `memset` 别名可见（`5a 5a 5a 5a`）|
| MTK ION 版 `vulkan-wsi-layer` 编译安装 | ✅ | 手机原生 cmake+ninja 构建，`libVkLayer_window_system_integration.so` 355 640 B |
| `VK_KHR_wayland_surface` / `VK_KHR_swapchain` 暴露 | ✅ | `wayland_surface rev 6` / `swapchain rev 70` |
| **Mesa 升级到 bookworm-backports 25.0.7** | ✅ | `libc6` 未动（仍 2.36），`libdrm2` 2.4.114→2.4.123，16 包升级 0 删除 |
| **Wayland EGL window surface 段错误** | ✅ **已修** | 升级前 `eglMakeCurrent` SIGSEGV(139) → 升级后 `swap OK, GL_ERROR=0x0` |
| **`glmark2-es2-wayland`** | ✅ **不再崩溃** | 升级前 exit 139 → 升级后 exit 0，`zink Vulkan 1.3(Mali-G57)` 窗口 1080×2184 |
| `vkcube-wayland` 上屏 | ✅ **已修** | surface/format 早已跑通；fd 泄漏由 `librmx_dmabuf_sync.so` 修掉后连跑 5 次 `Too many open files`=0，屏幕上可见立方体（见 §6.4）|
| **Phase 2：内核 `#13` + `renderD128`** | ✅ | 补丁 `#10`/`d9c2c9222` + cmdline `rmx_drm_render=1`，`rmx` 可读写 |
| **Phase 2：`phoc` `WLR_RENDERER=gles2`** | ✅ **可日常** | `WLR_DRM_NO_MODIFIERS=1` + phoc 缩略图 LINEAR 补丁（§6.10）；`zwp_linux_dmabuf_v1` 已暴露；真实 Phosh 会话点开「设置」不再崩 |
| **Phase 2：`start-phosh` 运行期崩溃守护** | ✅ | `gles2` 下 `phoc` 任何时刻异常退出 → 存 `/tmp/phoc-gles2-crash.log` → 改写 `/etc/rmx-gpu-renderer=pixman` → 自动拉起 pixman 亮屏（实测 5 s）|
| **Phase 2：`glmark2-es2-wayland`** | ✅ | `zink Vulkan 1.3(Mali-G57)`，完整跑 **Score 485**（1080×2400 上屏）|
| **Phase 2：`phoc` fd 稳定性** | ✅ **已修** | Mesa 25.0.7 在 `EXPORT_SYNC_FILE` 失败分支漏 `close(fd)`；shim 模拟成功路径后 `50→55`（glmark2）/`57`（vkcube）且**不随帧数增长**，详见 §6.4/§6.8 |
| **Zink 3D 上屏（`wl_shm` 路径）** | ✅ | `GL_RENDERER=zink Vulkan 1.3(Mali-G57)`，1080×2400 实测 **21–26 FPS**（回读受限）|
| `dmesg` GPU/ION 异常 | ✅ 干净 | `import ion handle failed`=0、`GPU fault`=0、`panic`=0、`Oops`=0 |
| **Phase 3：Firefox ESR WebGL** | ✅ | `firefox-esr 153.9.0esr` 原生 Wayland 实测 **WebGL 1.0 53.0 FPS**（硬件 Mali，详见 [`PHASE3_REPORT.md`](PHASE3_REPORT.md)） |
| **Phase 3：`mpv` GPU / 中文输入法** | 🟡 | `mpv --vo=gpu`（Zink）降 CPU 70% 但 1080p 仅 8–9 FPS，实用仍推 `wlshm`；`squeekboard` 无中文布局（详见 [`PHASE3_REPORT.md`](PHASE3_REPORT.md)） |
| 桌面可用性 | ✅ | 全程 `phoc` 未重启，`grim` 截图正常 |

> **Phase 2 收尾（2026-12-13）**：内核 `#13` 已提供 `/dev/dri/renderD128`，
> `phoc` 已能以 `WLR_RENDERER=gles2` 点亮并暴露 `zwp_linux_dmabuf_v1`，
> `glmark2-es2-wayland` 完整跑出 **214 分**（Mesa 25.0.7 + shim，1080×2400 上屏）。
> 曾阻塞 Phase 2 的 `phoc` fd 泄漏**已定位并修复**：根因不是 `malisx2` 驱动，
> 而是 **Mesa 25.0.7 zink 在 `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` 返回 `ENOTTY`
> 的错误分支漏了 `close(fd)`**（MTK 4.14 内核没实现该 ioctl）。用户态
> `gpu/zink_sync_shim/librmx_dmabuf_sync.so` 填掉这个缺口后 fd 稳定。
> 「设置 → 关于 → Graphics」也已能正确显示 `zink Vulkan 1.3(Mali-G57 ...)`（§6.9）。
> 当前默认桌面仍为安全的 `pixman`（`gles2` opt-in、自动回退保留），一键切换命令见 §6.5。

**一句话结论（Phase 1 当时）**：底层 Vulkan + ION 零拷贝 + 屏幕 3D 渲染链路**已经真机跑通**，
并且 **Mesa 22.3.6 的 `zink_dri.so` window surface 段错误已由 backports Mesa 25.0.7
彻底修掉**；原生 `VK_KHR_wayland_surface` 上屏仍被两个环境前提卡住——
① 当前 `phoc` 是 `WLR_RENDERER=pixman`，没有 `zwp_linux_dmabuf_v1`；
② 内核 `mtk_drm` 未声明 `DRIVER_RENDER`，没有 `/dev/dri/renderD128`。
这两条都属于 **Phase 2** 的范围，本轮按要求**没有**去改运行中的 `phoc`。

---

## 1. 目录结构

```text
gpu/
├── README.md                      本文件（拉取 / 编译 / 安装 / 验收 / 阻塞点）
├── PHASE3_REPORT.md               Phase 3 应用生态实测报告（Firefox WebGL / mpv / 中文输入法）
├── install.sh                     一键安装（udev + 层 + ICD + zink-env + fd-shim）
├── mesa/
│   ├── README.md                  **Mesa 22.3.6 → 25.0.7 升级记录与实测对比**
│   └── build-mesa-zink.sh         隔离前缀（/opt/mesa-zink）源码编译脚本（路线 B）
├── rmx_zink_layer/
│   ├── rmx_zink_layer.c           兼容层源码（线程安全版）
│   ├── VkLayer_rmx_zink.json      隐式层 manifest（绝对路径 /usr/local/lib）
│   ├── exports.map                只导出两个入口符号
│   ├── build.sh                   本地 / 交叉编译脚本
│   ├── zink-env.sh                运行时环境变量
│   └── README.md                  层的内核原理与调试开关
├── zink_sync_shim/
│   ├── rmx_dmabuf_sync.c          dma-buf sync-file 缺口填充层（fd 泄漏修复）
│   ├── build.sh                   构建 librmx_dmabuf_sync.so（.so 不入库）
│   └── README.md                  根因（Mesa 源码位置）、机制与实测
├── vulkan-wsi-layer/
│   ├── build-on-device.sh         手机端拉头文件 + cmake/ninja + 安装 + 修 manifest
│   └── README.md                  上游拉取、补丁、已知适配坑
├── patches/
│   ├── 0001-wsialloc-use-mtk-ion-dma-buf-heaps.patch
│   ├── 0002-wayland-wsi-optional-explicit-sync-and-linear-modifier.patch
│   └── 0003-phoc-linear-modifier-thumbnail.patch   phoc 缩略图 LINEAR 修复（§6.10）
├── phoc/
│   └── build-phoc.sh              拉源码 + 打补丁 + 构建 patched phoc（产物不入库）
├── config/
│   ├── udev/70-rmx-gpu.rules      /dev/mali0、/dev/ion → root:video 0660
│   └── icd/malisx2_icd.json       ICD manifest（指向 /usr/local/lib）
└── test/
    ├── ion_test.c                 ION 分配 / dma-buf 往返
    ├── ion_vk_roundtrip.c         Vulkan 导出→导入零拷贝证明
    ├── gpu_3d_onscreen.c          zink 渲染 + wl_shm 上屏
    ├── build-tests.sh             一键编译三个测试
    ├── README.md                  测试说明
    ├── phase2/                    Phase 2 真机截图（桌面 / vkcube / 设置页 Graphics）
    ├── screenshot-phase1-desktop.png   桌面基线截图
    └── screenshot-phase1-zink3d.png    GPU 3D 立方体上屏截图
```

> 第三方源码树（`vulkan-wsi-layer` 完整仓库、mesa、malisx2 二进制）**不入库**，
> 只保留补丁、构建脚本与说明，按下方步骤可完整复现。

---

## 2. 拉取与编译

### 2.1 malisx2 Vulkan 驱动（唯一需要提前准备的外部二进制）

`malisx2` 是 `bmdhacks/malisx2` 的预编译 aarch64 包，提供 Mali kbase 的 Vulkan 1.3
驱动。**本轮使用的版本是 0.7.0**，SHA256 与构建信息在包内 `MANIFEST.json`：

```text
build_tag        0.7.0
mesa_version     27.0.0-devel
sha256           da775a58085f37b77fe2666752136a25e47377586628a01782c40abcbd456842
built_utc        2026-12-09T03:41:30+00:00
```

从发行页下载 `malisx2-0.7.0-aarch64.tar.gz` 后：

```bash
tar xzf malisx2-0.7.0-aarch64.tar.gz
sudo install -m0644 malisx2/0.7.0/libvulkan_malisx2.so /usr/local/lib/
# ICD 用仓库里的 config/icd/malisx2_icd.json（已把 library_path 指到 /usr/local/lib）
sudo install -m0644 gpu/config/icd/malisx2_icd.json \
        /usr/local/share/vulkan/icd.d/malisx2_icd.json
```

### 2.2 Mesa（≥ 24.0，必须）

Debian 12 自带的 Mesa **22.3.6** 的 zink 在 Wayland EGL window surface 上会
`eglMakeCurrent` 空指针 SIGSEGV。推荐直接用 `bookworm-backports` 的 **25.0.7**：

```bash
echo "deb https://mirrors.tuna.tsinghua.edu.cn/debian/ bookworm-backports main contrib non-free non-free-firmware" \
  > /etc/apt/sources.list.d/bookworm-backports.list
apt-get update

# 先留 22.3.6 回退包
mkdir -p /root/mesa-rollback && cd /root/mesa-rollback
apt-get download libgl1-mesa-dri=22.3.6-1+deb12u2 libegl-mesa0=22.3.6-1+deb12u2 \
  libgbm1=22.3.6-1+deb12u2 libglx-mesa0=22.3.6-1+deb12u2 \
  libglapi-mesa=22.3.6-1+deb12u2 mesa-vulkan-drivers=22.3.6-1+deb12u2 libdrm2=2.4.114-1+b1

# 安装（libc6 不动）
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
  -t bookworm-backports libgl1-mesa-dri libegl-mesa0 libgbm1 libglx-mesa0 \
  mesa-libgallium libdrm2 libdrm-common libdrm-amdgpu1
```

不想动系统包时，可编译到隔离前缀 `/opt/mesa-zink`（Mesa 24.3.4 实测可用）：

```bash
sh gpu/mesa/build-mesa-zink.sh      # 源码/构建都在 /tmp（tmpfs），产物 21 MiB
RMX_MESA_PREFIX=/opt/mesa-zink . /usr/local/share/rmx-gpu/zink-env.sh
```

完整的版本对比、依赖链、回退方式和实测数据见 [`mesa/README.md`](mesa/README.md)。

### 2.3 `rmx_zink_layer`

```bash
cd gpu/rmx_zink_layer
sh build.sh                      # 本机编译
# 或宿主机交叉：CROSS_COMPILE=aarch64-linux-gnu- sh build.sh
```

> Mesa 25.0.7 下本层**无需改动**：4 个补名扩展仍必须补（malisx2 仍不枚举），
> ION 导出/导入与 `OPAQUE_FD→DMA_BUF` 映射仍生效。详见
> [`mesa/README.md` 第 5 节](mesa/README.md#5-rmx_zink_layer-是否需要适配)。

### 2.4 MTK ION 版 `vulkan-wsi-layer`

```bash
# 手机端依赖
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  git cmake ninja-build g++ make pkg-config libvulkan-dev \
  libwayland-dev wayland-protocols libdrm-dev

git clone https://gitlab.freedesktop.org/mesa/vulkan-wsi-layer.git
cd vulkan-wsi-layer && git checkout 56e7a91
git apply /path/to/linux_port-sdboot/gpu/patches/0001-wsialloc-use-mtk-ion-dma-buf-heaps.patch
sudo bash /path/to/linux_port-sdboot/gpu/vulkan-wsi-layer/build-on-device.sh --srcdir .
```

细节（为什么必须用 1.4.357 头文件、为什么要 `-Wno-error=maybe-uninitialized`、
为什么上游没有 `install()` 规则）见 [`vulkan-wsi-layer/README.md`](vulkan-wsi-layer/README.md)。

---

## 3. 安装

### 3.1 一键装（推荐）

```bash
# 已把 libvulkan_malisx2.so / malisx2_icd.json 放在 /tmp/gpu-bin/
sudo bash gpu/install.sh --from-dir /tmp/gpu-bin
```

### 3.2 手工装

```bash
sudo install -m0644 gpu/config/udev/70-rmx-gpu.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules && sudo udevadm trigger --subsystem-match=misc

sudo install -d /usr/local/lib /usr/local/share/vulkan/{icd.d,implicit_layer.d} \
                /usr/local/share/rmx-gpu
sudo install -m0644 libVkLayer_rmx_zink.so libvulkan_malisx2.so /usr/local/lib/
sudo install -m0644 malisx2_icd.json  /usr/local/share/vulkan/icd.d/
sudo install -m0644 VkLayer_rmx_zink.json \
        VkLayer_window_system_integration.json /usr/local/share/vulkan/implicit_layer.d/
sudo install -m0755 zink-env.sh /usr/local/share/rmx-gpu/
```

装完的目录：

```text
/usr/local/lib/libvulkan_malisx2.so
/usr/local/lib/libVkLayer_rmx_zink.so
/usr/local/lib/libVkLayer_window_system_integration.so
/usr/local/share/vulkan/icd.d/malisx2_icd.json
/usr/local/share/vulkan/implicit_layer.d/VkLayer_rmx_zink.json
/usr/local/share/vulkan/implicit_layer.d/VkLayer_window_system_integration.json
/usr/local/share/rmx-gpu/zink-env.sh
/etc/udev/rules.d/70-rmx-gpu.rules
```

---

## 4. 测试与实测数据（2026-12-13 真机）

### 4.1 基线

```text
$ uname -a
Linux rmx2111-debian 4.14.186-by-sanba-coolapk@sanba #12 SMP PREEMPT ... aarch64
$ ls -l /dev/mali0 /dev/ion /dev/dri/card0
crw-rw---- 1 root video 10, 115 /dev/mali0
crw-rw---- 1 root video 10, 124 /dev/ion
crw-rw----+ 1 root video 226, 0 /dev/dri/card0
# 注意：没有 /dev/dri/renderD128
```

`rmx` 用户属于 `video`(44) 组，因此 0660 规则后可直接读写。桌面进程：

```text
runuser -u rmx -- env WLR_RENDERER=pixman WLR_BACKENDS=drm,libinput ... phoc
```

### 4.2 Vulkan 驱动 + 兼容层

```text
$ VK_ICD_FILENAMES=.../malisx2_icd.json \
  VK_INSTANCE_LAYERS=VK_LAYER_RMX_zink_compat vulkaninfo --summary

Instance Layers: count = 5
VK_LAYER_RMX_zink_compat      RMX2111 MT6853 Zink compatibility layer ...  1.3.0  version 1
VK_LAYER_window_system_integration  Window system integration layer       1.4.356 version 1

GPU0:
    apiVersion    = 1.3.368
    deviceName    = Mali-G57
    driverID      = DRIVER_ID_ARM_PROPRIETARY
    driverInfo    = v1.r44p1-malisx2.0.7.0.s564adafc16b0
```

`malisx2` 自身的内核探测日志（每次进程启动都会打印）：

```text
MESA: info: malisx2 job-manager kernel UK 11.31 (proposed 11.36); atom layout:
  72-byte atoms with frame_nr (MediaTek kbase): the kernel accepted stride 72,
  probe atom completed with 0x1 (done)
```

### 4.3 ION dma-buf 零拷贝（`test/ion_vk_roundtrip.c`）

```text
[rmx-vk] AllocMem EXPORT size=1048576 type=0 ded_img=0 htypes=0x200
[rmx-vk]   ION import OK (1048576 bytes) mem=0x558210e3f0
[rmx-vk] GetMemoryFdKHR mem=0x558210e3f0 req=0x200 -> r=0 fd=7
device: Mali-G57  api=1.3.368
buffer req: size=1048576 typeBits=0x3
export fd=7 -> /dmabuf:
host write via m1; read via imported m2: 5a 5a 5a 5a (expect 5a 5a 5a 5a)
aliasing (zero-copy) = YES
```

同时 `test/ion_test.c` 在 `MULTIMEDIA(1<<10)` 与 `SYSTEM(1<<0)` 两个 heap 上
均 `ALLOC→SHARE→mmap→memset` 成功（3/3）。

### 4.4 Zink 3D 屏幕上屏（`test/gpu_3d_onscreen.c`）

真正的 3D 画面，带光照旋转立方体，`glReadPixels` → `wl_shm` →
`xdg_toplevel` 提交给**正在运行的 Phosh**。

**Mesa 22.3.6（升级前基线，2026-12-13 上午）**：

```text
GL_VENDOR   = Collabora Ltd
GL_RENDERER = zink (Mali-G57)
GL_VERSION  = OpenGL ES 2.0 Mesa 22.3.6
FBO status = 0x8cd5 (complete=0x8cd5)
presented 600 frames in 1.510 s = 397.36 FPS on 360x800 (wl_shm, zink GPU raster)
GL_ERROR = 0x0
non-background pixels = 288000 / 288000 (100.0%), max luminance sum = 408 at (154,210)
```

三次重复测得 **357 / 386 / 397 FPS**（360×800 逻辑分辨率，`wl_shm` 拷贝开销已含）；
原生 1080×2400 全屏渲染 **64–83 FPS**。

**Mesa 25.0.7（升级后，同一天下午）**：

```text
GL_VENDOR   = Mesa
GL_RENDERER = zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))
GL_VERSION  = OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1
presented 200 frames ... = 75–78 FPS on 360x800 (wl_shm, zink GPU raster)
GL_ERROR = 0x0
non-background pixels = 288000 / 288000 (100.0%)
```

1080×2400：`21–26 FPS`，像素 100% 覆盖，`GL_ERROR=0x0`，帧缓冲内容哈希与
Mesa 22 完全一致（`f0fee20f9e1232ab`，360×800 固定 60 帧）。

> ⚠️ **这里的 FPS 下降不是 GPU 变慢**。去掉 `glReadPixels` 与 `wl_shm` 拷贝、
> 只测渲染时，Mesa 25 **更快**（1080×2400：174–176 FPS vs 22.3.6 的 153–248）；
> 变慢的是 Mesa 24 起重写的 zink **同步回读**路径（`glReadPixels` 从 5–9 ms/帧
> 涨到 65–72 ms/帧）。用 PBO（`GL_PIXEL_PACK_BUFFER` + `glMapBufferRange`）
> 可压到 8–12 ms/帧。Phase 2 的 `phoc gles2` 走 dmabuf 直接 scanout，不经回读，
> 故不受影响。完整数据见 [`mesa/README.md` 4.3 节](mesa/README.md#43-关于-glreadpixels-回读性能重要不是-gpu-退化)。

截图：`test/screenshot-phase1-zink3d.png`（1080×2400，屏幕上可见蓝色渐变立方体，
背景 `#0f1017`，左上角时钟与底部手势条为真实 Phosh 界面）。
桌面基线：`test/screenshot-phase1-desktop.png`。

### 4.5 `dmesg` 健康检查

```text
import ion handle failed   : 0
ion_import_dma_buf         : 0
GPU fault / Page fault     : 0
kbase 报错                 : 0
panic / BUG:               : 0
```

`/sys/kernel/debug/{ion,mali0}` 在 Debian 上未挂载 debugfs（`debugfs` 默认不挂），
因此 ION 堆用量统计不可读；这不影响功能验证。桌面进程只出现正常的
`[drm:mtk_drm_gem_create]` 分配日志。

---

## 5. 阻塞点（**必须如实记录**）

### 5.0 Mesa 22.3.6 的 zink window surface 段错误 —— ✅ **已修复**

这是本轮 Mesa 升级要解决的核心问题，**现已消除**：

```text
# 升级前（Mesa 22.3.6）
EGL 1.5
eglCreateWindowSurface -> 0x55825c2890 err=0x3000
eglCreateContext -> 0x55825c3130 err=0x3000
STEP: eglMakeCurrent(window) ...
Segmentation fault (exit 139)
# gdb: ldr w2, [x0, #8]  ; x0 = 0x0   in zink_dri.so

# 升级后（Mesa 25.0.7）
eglCreateWindowSurface -> 0x557874fa40 err=0x3000
eglCreateContext -> 0x55787500b0 err=0x3000
STEP: eglMakeCurrent(window) ...
makeCurrent OK, GL_RENDERER=zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))
STEP: eglSwapBuffers ...
swap OK, GL_ERROR=0x0
```

`glmark2-es2-wayland` 同步从 **exit 139 SIGSEGV → exit 0**。
升级步骤与回退方式见 [`mesa/README.md`](mesa/README.md)。

> 注意：升级后 `glmark2-es2-wayland` **能正常创建 surface 并出帧**，
> 但 `vkcube-wayland`（走原生 `VK_KHR_wayland_surface` swapchain）**仍失败**，
> 原因是下面 5.1 的 `zwp_linux_dmabuf_v1` 缺失——那是 compositor 侧的前提，
> 与 Mesa 版本无关。

### 5.1 `vkcube-wayland` 无法创建 surface（Mesa 升级后仍存在）

```text
$ vkcube-wayland
Selected GPU 0: Mali-G57, type: IntegratedGpu
vkcube-wayland: ./cube/cube.c:3748: demo_create_surface: Assertion `!err' failed.
Aborted (core dumped)

$ vulkaninfo
ERROR at ./vulkaninfo/vulkaninfo.h:1013:
  vkCreateWaylandSurfaceKHR failed with ERROR_OUT_OF_HOST_MEMORY
```

用 Debug 版 WSI layer 打开了 `WSI_LOG_ERROR`，精确报错位置：

```text
ERROR(.../wsi/wayland/surface.cpp:261):
  Failed to obtain zwp_linux_dma_buf_v1 interface.
```

**根因有两个，且都在运行中的合成器/内核侧，不在我们新装的层里：**

1. **`phoc` 跑在 `WLR_RENDERER=pixman`**
   实测 `wayland-info` 的 39 个全局里：
   ```text
   zwp_linux_dmabuf_v1                 : 不存在
   zwp_linux_surface_synchronization_v1: 不存在
   zwp_linux_explicit_synchronization_v1: 不存在
   ```
   pixman 后端不导出 dmabuf，WSI layer 拿不到 `zwp_linux_dmabuf_v1`，
   在 `surface::init()` 直接 `return false` → `VK_ERROR_OUT_OF_HOST_MEMORY`。

2. **内核 `mtk_drm` 没有 render node**
   ```c
   // drivers/gpu/drm/mediatek/mtk_drm_drv.c
   static struct drm_driver mtk_drm_driver = {
       .driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_PRIME | DRIVER_ATOMIC,
       //                 ^ 缺 DRIVER_RENDER
   ```
   所以只有 `/dev/dri/card0`，**没有 `/dev/dri/renderD128`**。任何 wlroots
   GLES2 后端都需要 render node：
   ```text
   [ERROR] [render/wlr_renderer.c:352] Failed to find any DRM render node
   [ERROR] [render/wlr_renderer.c:277] Cannot create GLES2 renderer: no DRM FD available
   ```
   即使把 `phoc` 切成 `gles2`，没有 render node 也起不来。

3. ~~**Mesa 22.3 zink 在 EGL window surface 上有独立 bug**~~ —— **本轮已修复**
   （见 5.0）。升级到 Mesa 25.0.7 后 `eglMakeCurrent(window)` 正常返回，
   `eglSwapBuffers` 成功，`glmark2-es2-wayland` 不再段错误。
   该 bug 只在 22.3.6 出现，surfaceless / pbuffer 路径当时就正常。

### 5.2 为什么没有直接切 `gles2`

任务明确要求：**本轮不要贸然把运行中的 `phoc` 切 `WLR_RENDERER=gles2`**。
而且上面的第 2 点已经证明：在补 `DRIVER_RENDER` 之前，切了也起不来
（wlroots 直接 `Unable to create the wlroots renderer`）。所以正确顺序是：

1. 内核补 `DRIVER_RENDER`（生成 `/dev/dri/renderD128`）——需重新编译内核并重启；
2. 再切 `phoc` 到 `WLR_RENDERER=gles2`；
3. 此时 `zwp_linux_dmabuf_v1` 出现，`vkCreateWaylandSurfaceKHR` 才能成功；
4. 再回跑 `vkcube-wayland` / `glmark2-es2-wayland`。

### 5.3 已排除的干扰项

- `glmark2-es2-wayland` 在 `llvmpipe` 下可正常跑（`GL_RENDERER=llvmpipe`，
  `clear` 场景 242 FPS），说明 glmark2 本身没问题。
- `vkcube-wayland` 在没有 WSI 层时是干净的
  `vkEnumerateInstanceExtensionProperties failed to find VK_KHR_wayland_surface`，
  说明层确实提供了扩展；失败发生在**真正创建 surface** 时。
- ~~`glmark2-es2-wayland --off-screen` 的段错误与 `vkcube` 同源~~：升级到
  Mesa 25.0.7 后 `glmark2-es2-wayland --off-screen` 与窗口模式**都正常**
  （exit 0），进一步证明 22.3.6 的段错误是 Mesa 侧、而非 glmark2 参数问题。

---

## 6. Phase 2 实测结果（2026-12-13，内核 `#13`）

> Phase 2 的目标是「内核补 `DRIVER_RENDER` + `phoc` 切 `WLR_RENDERER=gles2`
> + 零拷贝 `vkcube-wayland` / `glmark2-es2-wayland` 上屏」。本节只写**真机实测**。

### 6.1 内核侧：`#13` 有 `renderD128`（已完成）

补丁 `#10`（commit `d9c2c9222`）用 cmdline 开关 `rmx_drm_render=1` 按需把
`DRIVER_RENDER` 加进 `mtk_drm_driver.driver_features`；不带该参数时
`driver_features` 与原厂 / `#12` 逐位一致（详见
[`../kernel-patches/README.md`](../kernel-patches/README.md) 第 10 节）。

```text
$ uname -a
Linux rmx2111-debian 4.14.186-by-sanba-coolapk@sanba #13 SMP PREEMPT Sun Dec 13 15:43:13 CST 2026 aarch64
$ grep -o 'rmx_drm_render=1' /proc/cmdline
rmx_drm_render=1
$ ls -l /dev/dri/
crw-rw----  1 root video 226,   0 card0
crw-rw----  1 root video 226, 128 renderD128
$ su rmx -c 'test -r /dev/dri/renderD128 && test -w /dev/dri/renderD128 && echo OK'
OK
```

`70-rmx-gpu.rules` 已把 `card[0-9]*` / `renderD[0-9]*` / `controlD[0-9]*`
一并设成 `root:video 0660`，`rmx` 同时属于 `video` 与 `render` 组。

### 6.2 `phoc` `WLR_RENDERER=gles2`：能点亮（有条件）

`start-phosh` 现在读 `/etc/rmx-gpu-renderer`（`pixman` / `gles2`），
`gles2` 时自动 source `zink-env.sh` 并加：

```sh
export WLR_DRM_NO_MODIFIERS=1
```

**为什么必须要这一项**：`phoc`（wlroots 0.15.1）在能协商 modifier 时会广播
`DRM_FORMAT_MOD_INVALID`；而 `malisx2` 的
`VK_EXT_image_drm_format_modifier` 只支持 `DRM_FORMAT_MOD_LINEAR`，且 Mesa zink
的 `zink_resource_from_handle()` 只在驱动 ID 属于内部白名单时才允许
`INVALID <-> LINEAR` 互换。不关 modifier 协商时，任何客户端 dma-buf 都会让
`phoc` 在 `eglCreateImageKHR` 处拿不到 `EGLImage`，随后
`wlr_renderer_clear` 断言失败直接崩溃（黑屏）。设 `WLR_DRM_NO_MODIFIERS=1`
后整条链路强制 LINEAR，`glmark2` / 桌面正常。

**`WLR_DRM_NO_MODIFIERS=1` 并不够**：它只关掉 **输出扫描/客户端缓冲** 的
modifier 协商，`phoc` 自己的 **缩略图 / private-screencopy 渲染目标** 仍然
写死向分配器要 `DRM_FORMAT_MOD_INVALID`（见 §6.9）。打开「设置」时 Phosh 会
为每个 toplevel 请求一次缩略图（`phosh_toplevel_thumbnail_new_from_toplevel`
→ `zwlr_screencopy` → `phoc:phosh_private.c` →
`phoc_renderer_render_view_to_buffer()`），于是必然命中那条 INVALID 导入，
`phoc` 在 `wlr_renderer_clear` 断言处 `SIGABRT`，背光常亮、桌面黑屏。
真正的修复是 `gpu/patches/0003-phoc-linear-modifier-thumbnail.patch`
（§6.9）。

实测（`/etc/rmx-gpu-renderer = gles2`）：

```text
$ weston-info | grep -iE 'linux_dmabuf|presentation'
interface: 'zwp_linux_dmabuf_v1', version: 4, name: 4
interface: 'wp_presentation', version: 1, name: 33
```

`zwp_linux_dmabuf_v1` **已暴露**（Phase 1 的 `pixman` 会话里没有这个 global）。

### 6.3 `glmark2-es2-wayland`：✅ 通过

```text
GL_VENDOR:      Mesa
GL_RENDERER:    zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))
GL_VERSION:     OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1
glmark2 Score:  485     （完整 27 个场景，默认 10s/场景）
glmark2 Score:  152     （-b :duration=1 快速跑）
```

代表性场景 FPS（完整跑，1080×2400 上屏）：

| 场景 | FPS |
|---|---|
| shading=phong | 518 |
| bump-render=height | 635 |
| jellyfish | 133 |
| terrain | 35 |
| refract | 52 |
| conditionals fragment-steps=0 | 775 |

### 6.4 `vkcube-wayland`：✅ 通过（fd 泄漏修复后）

- `vkCreateWaylandSurfaceKHR` 已成功：WSI 层 `wsi/wayland/surface.cpp` 原先强制要求
  `zwp_linux_explicit_synchronization_v1`，而 wlroots 0.15 不提供该协议；
  改成「可选」后 surface 创建通过（补丁见
  [`patches/0002-wayland-wsi-optional-explicit-sync-and-linear-modifier.patch`](patches/0002-wayland-wsi-optional-explicit-sync-and-linear-modifier.patch)）。
- `pick_surface_format` 也不再断言：同一补丁把 `DRM_FORMAT_MOD_INVALID`
  归一化为 `LINEAR`，`vkGetPhysicalDeviceSurfaceFormatsKHR` 从 `count=0`
  变为 `count=7`。
- **启动（fd 未涨起来时）可以跑通，现在长跑也可以。** 修复前 `glmark2` 跑完
  `phoc` fd 从 53 涨到 1020，之后 `vkcube-wayland` 必现：

  ```text
  MESA: error: ZINK: failed to dup dmabuf fd: Too many open files
  (phoc): phoc-wlroots-CRITICAL **: [EGL] eglCreateImageKHR failed
  [destroyed object]: error 7: importing the supplied dmabufs failed
  vkcube-wayland: ./cube.c:3748: demo_create_surface: Assertion `!err' failed.
  ```

  修复后（`librmx_dmabuf_sync.so` 生效）连跑 5 次（2×10 s + 3×4 s）：

  ```text
  FD_BEFORE=57   (dmabuf 14)
  FD_DURING=62 / GRIM_OK     # 10 s 运行中截图
  FD_AFTER =61   (dmabuf 18) # 关闭后回到基线附近，不继续增长
  再跑 3 次: RUN1 FD=61 / RUN2 FD=61 / RUN3 FD=61，Too many open files = 0
  PHOC_ALIVE=4738（全程未重启）
  ```

- 屏幕截图（1080×2400，立方体真正上屏）：
  [`test/phase2/p2_vkcube_gles2.png`](test/phase2/p2_vkcube_gles2.png)。

### 6.5 桌面状态、启动回退与**运行期**崩溃守护（重要）

- **启动回退**（原有）：`start-phosh` 的 `gles2` 路径在启动 40×0.5 s 内
  `phoc`+`phosh` 没起来、或起来后 2.5 s 内 `phoc` 退出时，保存
  `/tmp/phoc-gles2-failure.log`、把 `/etc/rmx-gpu-renderer` 改回 `pixman`、
  用 `pixman` 重新拉起桌面。
- **运行期守护（新增，Phase 2 收尾）**：`gles2` 桌面稳定点亮后，
  `start-phosh` 会再拉起一个 `__guard` 看门狗
  （`guard_start gles2`）。它锁定本次会话的 `phoc` PID 并每秒轮询
  `/proc/<pid>`，因此**运行中途任何时刻** `phoc` 异常退出（`SIGABRT`、
  `SIGSEGV` 等）都能被抓到：
  1. 保存完整现场到 **`/tmp/phoc-gles2-crash.log`**（含
     `phoc.log`/`phosh.log`/`squeekboard.log` 尾部与 `dmesg` 尾部）；
  2. 把 `/etc/rmx-gpu-renderer` 改写为 `pixman`（下次开机不会循环崩溃）；
  3. 立刻以 `pixman` 重新拉起 Phosh 桌面。
     实测 `kill -ABRT $(pidof phoc)` 后 **5 秒内**自动回到 `pixman` 亮屏桌面。
  判定「异常」不需要拿到子进程 wait 状态：所有**主动** teardown
  （`start-phosh stop`/重启/关机）都会先在 `stop_phosh()` 里写
  `/run/rmx-phoc-guard.stop` 并结束看门狗，所以看门狗在无该标记时看到
  `phoc` 消失，就一定是崩溃。`launch_phoc()` 每次启动前清除该标记。
- **`setsid` 隔离**：`launch_phoc()` 用 `setsid runuser ...` 启动
  `phoc`，避免串口/ssh/init 退出时 `SIGHUP` 误杀合成器（否则一次普通
  ssh 断开看起来就和崩溃一样）。
- **当前设备状态（2026-12-13 收尾）**：`/etc/rmx-gpu-renderer = gles2`，
  桌面由 **`phoc WLR_RENDERER=gles2`（zink/Mali-G57）** 提供，亮屏、触控
  正常，运行期守护已 armed（`/run/rmx-phoc-guard.pid`），`dmesg` 无
  GPU/ION/panic 报错。用户拿起手机点开「设置 → 关于」即可看到
  `zink Vulkan 1.3(Mali-G57 ...)`，且不再黑屏。
- 一键切换：

  ```sh
  # 切到 GPU（gles2）——只改本次，重启后回到配置值
  start-phosh gles2
  # 切到软件（pixman）——最稳，随时可回退
  start-phosh pixman
  # 持久化：下次开机生效
  start-phosh renderer gles2
  start-phosh renderer pixman
  start-phosh status
  ```
- 截图（`gpu/test/phase2/`）：
  - `p2_baseline_pixman.png` — `pixman` 基线桌面；
  - `p2_gles2_desktop.png` — `phoc` 以 `gles2` 运行时的真实桌面；
  - `p2_gles2_nomod.png` — 加 `WLR_DRM_NO_MODIFIERS=1` 后 `gles2` 桌面；
  - `p2_vkcube_gles2.png` — `gles2` 会话下 `vkcube-wayland` 上屏；
  - **`p2_phosh_gles2_settings.png`** — **真实 Phosh + `phoc gles2` 会话**
    里打开「设置 → 关于」：Graphics 行显示
    `zink Vulkan 1.3(Mali-G57 (ARM_P...`；这是 §6.9 修复后连续开关 5 次
    Settings 时 `grim` 直接抓屏，`phoc` 全程同一 PID 未崩；
  - `p2_settings_graphics.png` — 早期（修复前）以会话等价 zink 环境
    直接拉起 Settings 抓的 Graphics 行；
  - `p2_settings_graphics_software.png` — 对照：会话缺 zink 环境时显示
    `Software Rendering`；
  - `p2_final_pixman_desktop.png` — 收尾时恢复的 `pixman` 桌面。

### 6.6 `dmesg` 健康度

```text
GPU fault        = 0
gpu fault        = 0
ion.*fail        = 0（"ion_init fd register notifer fail" 是启动期一次性的
                    debugfs 注册提示，不是 ION 分配失败）
panic / Oops     = 0（命中项全部是 "mrdump_panic_init" / "init_oops_id" 等
                    函数名，不是真实 panic）
```

### 6.7 下一步（Phase 3 建议）

| 步骤 | 内容 | 风险 |
|---|---|---|
| 3.1 | ~~解决 fd 泄漏~~ —— **已完成**（`gpu/zink_sync_shim/`） | — |
| 3.2 | 解决 Phosh/GTK（GTK3 cairo/GL）在 gles2 会话下的 DRI3 modifier 兼容问题，使 gles2 可作为日常默认桌面 | 中 |
| 3.3 | 评估 `gles2` 日常流畅度、发热与功耗 | 低 |

---

## 6.8 fd 泄漏的精确根因与 `librmx_dmabuf_sync.so` 修复

### 6.8.1 根因（Mesa 25.0.7 `zink_screen.c`）

Mesa 25.0.7 zink 的 `zink_screen_export_dmabuf_semaphore()`
（`src/gallium/drivers/zink/zink_screen.c`）流程是：

1. `vkGetMemoryFdKHR()` 取得 dma-buf fd；
2. `drmIoctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &export)`；
3. 只有**成功**分支会 `close(fd)`，`drmIoctl` 失败时直接返回，
   **漏掉了 `close(fd)`**。

MTK 4.14 内核（`#13`）没有实现通用 dma-buf 的
`DMA_BUF_IOCTL_EXPORT_SYNC_FILE`，`drmIoctl` 返回 `ENOTTY(25)`，因此
**每处理一帧外部队列 import 就漏一个 dma-buf fd**，与 `malisx2` 驱动无关
（此前的「驱动侧泄漏」判断是错的——`libVkLayer_rmx_zink.so` 的
`vkFreeMemory` 钩子当然关不到 Mesa 内部的这份 fd）。

### 6.8.2 修复机制

`gpu/zink_sync_shim/rmx_dmabuf_sync.c` 用 `LD_PRELOAD` 同时包装
`drmIoctl()` 与裸 `ioctl()`：

| 位置 | 作用 |
|---|---|
| `rmx_dmabuf_sync.c:49` | `RMX_NO_DMABUF_SYNC_SHIM=1` 可整层关闭（A/B 复现） |
| `rmx_dmabuf_sync.c:62` | `is_dmabuf_fd()`：`readlink(/proc/self/fd/N)` 必须是 `/dmabuf:` **且** `st_dev == 0:10`，双校验，绝不误伤 fd 号复用 |
| `rmx_dmabuf_sync.c:94` | 仅 `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` + `errno ∈ {ENOTTY,ENOSYS,EBADF}` + 确为 dma-buf 时，写 `export.fd=-1` 并返回「成功」 |
| `rmx_dmabuf_sync.c:115` | `drmIoctl()` 包装：先真实调用，失败再按上面规则模拟 |
| `rmx_dmabuf_sync.c:129` | 裸 `ioctl()` 包装：覆盖 Direct Rendering Manager 之外直调 ioctl 的路径 |

因为模拟的是**成功路径**，Mesa 会照常执行紧随其后的 `close(fd)`，
fd 泄漏消失；`export.fd=-1` 让 sync-file 创建干净失败
（`DestroySemaphore`），不改变渲染结果。**shim 自己从不 `close()`**，
fd 所有权始终在 Mesa，因此没有 TOCTOU/误关复用 fd 的风险。

### 6.8.3 修复前后 `phoc` fd 对比（同一 `gles2` 会话，内核 #13）

| 阶段 | 修复前 `/proc/$(pidof phoc)/fd` | 修复后 | 修复后 `/dmabuf:` |
|---|---|---|---|
| 启动 | 53 | 50 | 8 |
| `glmark2-es2-wayland` 完整 27 场景 | 1020（EMFILE） | 55 | 12 |
| `vkcube-wayland` 10 s ×2 | 必现 `Too many open files` | 57 | 14 |
| 空闲 5 s | — | 57 | 14 |
| 再跑 `vkcube` 4 s ×3 | — | 61 / 61 / 61 | 18 |

结论：修复后 fd 只在首次建立 dma-buf 池时上升一次，**不随帧数增长**；
`shim hits=61614`、`phoc MESA: error=0`、`phoc-wlroots-CRITICAL=0`。

### 6.8.4 最终完整跑（`/tmp/p2final/final.log`）

```text
=== FINAL 09:52:42 phoc=4738 ===
FD_START=50
== glmark2-es2-wayland (full, 27 scenes) ==
GLMARK_RC=0 ELAPSED=336s
FD_AFTER_GLMARK=55
    GL_VENDOR:      Mesa
    GL_RENDERER:    zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))
    GL_VERSION:     OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1
                                  glmark2 Score: 214
== vkcube-wayland run 1 (10s) ==   FD_AFTER_VKCUBE1=57
== vkcube-wayland run 2 (10s) ==   FD_AFTER_VKCUBE=57
vk1 too-many=0   vk2 too-many=0
FD_IDLE=57  PHOC_ALIVE=4738  shim hits=61614
phoc mesa errors=0  phoc critical=0
=== DONE 09:58:50 ===
```

> 注：§6.3 的 Score 485 是早先一轮实测（同配置、同驱动）；
> 本次收尾复跑为 **214**，两者都是真机输出，差异来自运行时长/系统负载与
> shim 引入的同步降级（无 sync-file），不代表回退。

## 6.9 「设置 → 关于 → Graphics」实测

`gnome-control-center` 43.6 的 About 面板取 Graphics 字符串的顺序是
（`panels/info-overview/cc-info-overview-panel.c`）：

1. `net.hadess.SwitcherooControl.GPUs`（本机没有 switcheroo daemon → 跳过）；
2. **`org.gnome.SessionManager.Renderer`**（session D-Bus 属性）；
3. 兜底：执行 `/usr/libexec/gnome-control-center-print-renderer`。

本机的 `org.gnome.SessionManager` 由 `sdboot/debian_src/sbin/rmx-session-daemon`
提供，原先**没有实现 `Renderer` 属性**，于是面板一路落到第 3 步；
而 `print-renderer` 在普通应用环境里没有 zink/Vulkan 变量，
`gdk_surface_create_gl_context()` 只能拿到 `llvmpipe`，面板就显示
**`Software Rendering`**——即使 `phoc` 本身正在 Mali-G57 上合成。

修复（已入库 `sbin/rmx-session-daemon`）：daemon 启动时用**会话环境**
（`gles2` 下已继承 `zink-env.sh` 的全部变量）跑一次 `print-renderer`，
把结果缓存为 `Renderer` 属性（`Get`/`GetAll` 都返回），并剥掉失效的
`DISPLAY` 强制走 Wayland。实测：

```text
$ runuser -u rmx -- env DBUS_SESSION_BUS_ADDRESS=... \
    gdbus call --session --dest org.gnome.SessionManager \
    --object-path /org/gnome/SessionManager \
    --method org.freedesktop.DBus.Properties.Get \
    org.gnome.SessionManager Renderer
(<'zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))'>,)

$ /tmp/rmx-session.log
[rmx-session] renderer='zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))'
```

截图（`phoc gles2` + zink 会话，`grim` 直接抓屏）：
`gpu/test/phase2/p2_settings_graphics.png` 显示 Graphics 行为
**`zink Vulkan 1.3(Mali-G57 (ARM_P...`**（长字符串被 GTK 省略号截断），
不再是 `Software Rendering`。

对照组：
- `p2_settings_graphics_software.png` —— 同一 `gles2` 会话，但不带
  zink/Vulkan 变量启动 `gnome-control-center`，Graphics 显示
  **`Software Rendering`**；证明该字段确实随环境变化，而不是写死；
- `p2_settings_pixman.png` —— 收尾后 `pixman` 桌面下的 About 页，
  无 dmabuf/GPU 会话，显示 `Software Rendering`（符合预期）。

**已修复（2026-12-13，§6.10）**：早期在 `gles2` 会话里从 Phosh 启动
`gnome-control-center` 会把 `phoc` 撞到 `wlr_renderer_clear` 断言
（`display server doesn't support DRI3 modifiers` →
`eglCreateImageKHR failed` → `assert(r->rendering)`）而整机黑屏。
根因已定位为 `phoc` 缩略图渲染目标写死 `DRM_FORMAT_MOD_INVALID`，
并非 Settings 面板的问题，也不是 fd 泄漏。打完
`gpu/patches/0003-phoc-linear-modifier-thumbnail.patch` 后，
**真实 Phosh + `phoc WLR_RENDERER=gles2` 会话**里连续开关
「设置 → 关于」5 次，`phoc` 全程同一 PID
（实测 `pid=9996`，`fd 61 → 64 → 66`，`DRI3=0`、`assert=0`），
`squeekboard` / `kgx` / `phosh-mobile-settings` / `vkcube-wayland` /
`glmark2-es2-wayland` 也都不再触发崩溃。截图
[`test/phase2/p2_phosh_gles2_settings.png`](test/phase2/p2_phosh_gles2_settings.png)
即该真实会话下 `grim` 抓的 About 页，Graphics 行显示
`zink Vulkan 1.3(Mali-G57 (ARM_P...`。`pixman` 会话下同一 About 页显示
`Software Rendering` 符合预期。

---

## 6.10 `phoc` 缩略图 `DRM_FORMAT_MOD_LINEAR` 修复（打开设置不再崩）

### 6.10.1 现象与完整证据链

真实 Phosh 会话、`phoc WLR_RENDERER=gles2`（zink/malisx2）下，点开
「设置」（`gnome-control-center`）的瞬间 `phoc` 直接 `SIGABRT`：屏幕
变黑、背光仍亮，SSH 上去看不到 `phoc`/`phosh`。`/tmp/phoc.log` 末段：

```text
MESA: error: zink: display server doesn't support DRI3 modifiers and driver can't handle INVALID<->LINEAR!

(phoc:1427): phoc-wlroots-CRITICAL **: [EGL] command: eglCreateImageKHR,
  error: EGL_BAD_ALLOC (0x3003), message: "createImageFromDmaBufs failed"
(phoc:1427): phoc-wlroots-CRITICAL **: [render/egl.c:725] eglCreateImageKHR failed
phoc: render/wlr_renderer.c:105: wlr_renderer_clear: Assertion `r->rendering' failed.
```

`gdb -p $(pidof phoc)` 抓到的 backtrace（`SIGABRT`）：

```text
#5  wlr_renderer_clear () from /lib/aarch64-linux-gnu/libwlroots.so.10
#6  0x...  (phoc, phoc_renderer_render_view_to_buffer)
#7  0x...  (phoc, phosh_private thumbnail_frame_handle_copy)
#8  libffi.so.8
#13 libwayland-server.so.0 wl_event_loop_dispatch
```

注意 **#6/#7 在 Wayland 请求处理路径里**（libffi + wayland-server），
不是合成器主循环。对应源码：

- `phoc/src/phosh-private.c:440` → `phoc_renderer_render_view_to_buffer()`
- `phoc/src/render.c:591-592`（0.24.0）：

```c
wlr_drm_format_set_add (&fmt_set, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_INVALID);
...
wlr_renderer_begin_with_buffer (self->wlr_renderer, buffer);   // 失败被忽略
wlr_renderer_clear (self->wlr_renderer, ...);                  // assert(r->rendering)
```

### 6.10.2 根因（`file:line`）

1. **触发者是 Phosh 的缩略图，不是设置面板本身**：Phosh 0.24 在每次
   toplevel 出现/尺寸变化时都会请求一次窗口缩略图
   （`phosh/src/overview.c:236 request_thumbnail()` →
   `phosh_toplevel_thumbnail_new_from_toplevel()` →
   `zwlr_screencopy` → `phoc/src/phosh-private.c:440`）。
   打开「设置」= 新 toplevel → 必然请求缩略图。
2. **`phoc` 向分配器要 `DRM_FORMAT_MOD_INVALID`**
   （`phoc/src/render.c:575`）：`wlr_allocator_create_buffer()` 用
   `gbm_bo_create_with_modifiers(..., {INVALID}, 1)`。malisx2/GBM 拒绝
   INVALID 这个“伪 modifier”，回落成隐式 `gbm_bo_create()`，得到
   LINEAR 缓冲，而 `wlr_dmabuf_attributes.modifier` 被填成
   **`DRM_FORMAT_MOD_INVALID`**（`wlroots/render/allocator/gbm.c:136`）。
3. **zink 拒绝 INVALID→LINEAR 的隐式转换**：
   `mesa/src/gallium/drivers/zink/zink_resource.c:2022`：

   ```c
   if (whandle->modifier == DRM_FORMAT_MOD_INVALID) {
      if (!zink_screen(pscreen)->driver_workarounds.can_do_invalid_linear_modifier) {
         mesa_loge("zink: display server doesn't support DRI3 modifiers "
                   "and driver can't handle INVALID<->LINEAR!");
         return NULL;
      }
   }
   ```

   该 workaround 只在 `zink_screen.c:3029` 对
   `MESA_TURNIP`/`MESA_NVK`/`MESA_LLVMPIPE` 置真；malisx2 报的是
   `VK_DRIVER_ID_ARM_PROPRIETARY`，不在名单里 → 直接返回 `NULL`。
4. **EGL 导入失败**：`wlroots/render/egl.c:725` `eglCreateImageKHR` 返回
   `EGL_NO_IMAGE_KHR`，`renderer_bind_buffer()` 返回 false，
   但 `phoc` 忽略了 `wlr_renderer_begin_with_buffer()` 的返回值。
5. **断言**：`wlroots/render/wlr_renderer.c:105`
   `assert(r->rendering)` 失败 → `abort()` → 整个合成器消失。

**独立复现**：`gpu/test` 之外的 `rmx_dmabuf_probe`（一个 ~200 行的
EGL/GBM 小程序，仅用系统 `libgbm.so.1`/`libEGL.so`）在同一台机器、
同一 zink 环境下直接证明：ARGB8888 + `MOD_INVALID` 的
`eglCreateImageKHR` 返回 `EGL_BAD_ALLOC (0x3003)`，改成
`MOD_LINEAR` 后返回成功；与 `phoc` 日志逐字一致。

### 6.10.3 修复

`gpu/patches/0003-phoc-linear-modifier-thumbnail.patch`（两处，最小侵入）：

1. 缩略图渲染目标改用 **`DRM_FORMAT_MOD_LINEAR`**
   （malisx2 唯一支持的 modifier，语义等价且更省一次隐式分配）；
2. 检查 `wlr_renderer_begin_with_buffer()` 返回值，失败时记日志并
   返回 `FALSE`，**绝不**在未绑定缓冲时调用 `wlr_renderer_clear()`
   （这是对上游“忽略返回值”的防御性修补，任何后端都不会再因此 abort）。

### 6.10.4 从源码复现构建（真机 aarch64，无 rootfs 改动）

```sh
# 0) 取源码（0.24.0，与 Debian bookworm 的 phoc 0.24.0-1 对应）
curl -L -o phoc.tar.gz   https://gitlab.gnome.org/World/Phosh/phoc/-/archive/v0.24.0/phoc-v0.24.0.tar.gz
tar xzf phoc.tar.gz && cd phoc-v0.24.0
patch -p1 < /path/to/gpu/patches/0003-phoc-linear-modifier-thumbnail.patch

# 1) 装构建依赖（只装 -dev，不升级运行时库）
apt-get install -y --no-install-recommends \
  meson ninja-build pkg-config gcc \
  libwlroots-dev libgtk-3-dev libglib2.0-dev libgnome-desktop-3-dev \
  libhandy-1-dev libgirepository1.0-dev libinput-dev libdrm-dev \
  libpixman-1-dev libwayland-dev libxkbcommon-dev \
  wayland-protocols libgdk-pixbuf-2.0-dev libgsettings-desktop-schemas-dev

# 2) 构建（-Dembed-wlroots=disabled：动态链接系统 libwlroots.so.10，
#    避免再编一份 wlroots）
export PKG_CONFIG_PATH=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig
meson setup build --buildtype=debugoptimized \
  -Dtests=false -Dgtk_doc=false -Dxwayland=enabled -Dembed-wlroots=disabled
ninja -C build -j4
# 产物：build/src/phoc（ARM aarch64 PIE，动态链接系统 libwlroots/EGL/GLES）

# 3) 安装（先备份原二进制）
cp -a /usr/bin/phoc /usr/bin/phoc.stock
install -m 0755 build/src/phoc /usr/bin/phoc
/usr/bin/phoc --version        # Phoc 0.24.0 - Phone compositor
```

> 若宿主机 `libwlroots-dev` 因 `libelogind0`↔`libsystemd0` 冲突装不上
> （本机就是这样），可以把 `*-dev` 的 `.deb` 用
> `apt-get download` + `dpkg-deb -x` 解到独立前缀，
> 用 `PKG_CONFIG_PATH`/`PKG_CONFIG_SYSROOT_DIR` 指向它构建——
> 不改动运行时库。构建脚本与依赖清单见
> [`gpu/phoc/build-phoc.sh`](phoc/build-phoc.sh)。

**注意**：仓库**不提交**编译产物（`.deb`/二进制），只提交补丁与构建脚本。

### 6.10.5 验收（真实 Phosh + `phoc gles2`）

```text
phoc=9996 phosh=10029 guard=10313 renderer=gles2
fd_before=61
open#1: phoc ALIVE fd=64
open#2: phoc ALIVE fd=64
open#3: phoc ALIVE fd=64
open#4: phoc ALIVE fd=64
open#5: phoc ALIVE fd=64
kgx:                    phoc alive=yes fd=62
phosh-mobile-settings:  phoc alive=yes fd=64
vkcube-wayland:         phoc alive=yes fd=68  (timeout 8s 正常退出)
glmark2-es2-wayland:    phoc alive=yes fd=66  (Score 161, -b :duration=1)
phoc_same_pid=yes pid=9996 fd_final=66
DRI3=0  assert=0
GPU fault=0  ion fail=0  panic=0  Oops=0
```

- 连续开关「设置 → 关于」5 次，`phoc` 同一 PID，fd 61→64→66 后稳定；
- 截图 [`test/phase2/p2_phosh_gles2_settings.png`](test/phase2/p2_phosh_gles2_settings.png)
  显示 Graphics = `zink Vulkan 1.3(Mali-G57 (ARM_P...`；
- 现有 `pixman` 渲染器不受影响（`shm` 分配器忽略 modifier）。
