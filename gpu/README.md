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
| `vkcube-wayland` 上屏 | ❌ 仍阻塞 | `demo_create_surface` 断言失败；`vkCreateWaylandSurfaceKHR = -1`（缺 `zwp_linux_dmabuf_v1`）|
| **Zink 3D 上屏（`wl_shm` 路径）** | ✅ | `GL_RENDERER=zink Vulkan 1.3(Mali-G57)`，1080×2400 实测 **21–26 FPS**（回读受限）|
| `dmesg` GPU/ION 异常 | ✅ 干净 | `import ion handle failed`=0、`GPU fault`=0、`panic`=0、`Oops`=0 |
| 桌面可用性 | ✅ | 全程 `phoc` 未重启，`grim` 截图正常 |

**一句话结论**：底层 Vulkan + ION 零拷贝 + 屏幕 3D 渲染链路**已经真机跑通**，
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
├── install.sh                     一键安装（udev + 层 + ICD + zink-env）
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
├── vulkan-wsi-layer/
│   ├── build-on-device.sh         手机端拉头文件 + cmake/ninja + 安装 + 修 manifest
│   └── README.md                  上游拉取、补丁、已知适配坑
├── patches/
│   └── 0001-wsialloc-use-mtk-ion-dma-buf-heaps.patch
├── config/
│   ├── udev/70-rmx-gpu.rules      /dev/mali0、/dev/ion → root:video 0660
│   └── icd/malisx2_icd.json       ICD manifest（指向 /usr/local/lib）
└── test/
    ├── ion_test.c                 ION 分配 / dma-buf 往返
    ├── ion_vk_roundtrip.c         Vulkan 导出→导入零拷贝证明
    ├── gpu_3d_onscreen.c          zink 渲染 + wl_shm 上屏
    ├── build-tests.sh             一键编译三个测试
    ├── README.md                  测试说明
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

## 6. 下一步（Phase 2 建议）

> **Mesa 上游障碍已扫清**（25.0.7 已装，window surface 不再崩，
> `rmx_zink_layer` 无需改动）。Phase 2 只剩下面两步环境前提。

| 步骤 | 内容 | 风险 |
|---|---|---|
| 2.1 | 内核 `mtk_drm_driver.driver_features` 加 `DRIVER_RENDER`，重编内核 | 中：需重启；保留旧 `boot_linux.img` 可一键回退 |
| 2.2 | 确认 `/dev/dri/renderD128` 出现，`eglinfo -B` 与 `cage`/`weston --use-gl` 能起 GLES2 | 低 |
| 2.3 | `start-phosh` 把 `WLR_RENDERER=pixman` 改为 `gles2`，保留 `RMX_RENDERER=pixman` 回退开关 | 中：可能黑屏，需串口/RNDIS 兜底 |
| 2.4 | 重跑 `vkcube-wayland` 与 `glmark2-es2-wayland`，采集 FPS 与 `dmesg` | 低 |
| 2.5 | 验收通过后再评估日常桌面流畅度、发热与功耗 | 低 |

---

## 7. 与仓库其它部分的衔接

- `../sdboot/debian_src/etc/udev/rules.d/70-rmx-gpu.rules` — 构建 rootfs 时自动装入
  （`sdboot/mkdebian.sh` 已加入名单）。
- `../sdboot/debian_src/usr/local/share/rmx-gpu/` — rootfs 内预置的 opt-in 运行时配置
  （`zink-env.sh`、ICD/层 manifest 副本、udev 规则副本），**不改变**默认 pixman 桌面。
- `mesa/README.md` — Mesa 22.3.6 → 25.0.7 的升级/回退步骤、依赖链与全部实测对比；
  `mesa/build-mesa-zink.sh` — 隔离前缀源码编译（路线 B，已验证 24.3.4）。
- `../HARDWARE_MATRIX.md`、`../README.md` — 已同步本轮实测状态。
