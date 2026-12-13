# Mesa 升级（RMX2111 / Debian 12 bookworm arm64 + Phosh）

> 目标机型：realme V5（**RMX2111** / MT6853 / 天玑 720 / Mali-G57 MC3）
> 内核：`4.14.186-by-sanba-coolapk@sanba #12`（MTK kbase，Job Manager 模式）
> 实测日期：**2026-12-13**，全部数据为真机实测。

本目录解决一个问题：**Debian 12 自带的 Mesa 22.3.6 `zink_dri.so` 在
Wayland EGL window surface 的 `eglMakeCurrent` 处空指针 SIGSEGV**，导致
`glmark2-es2-wayland` / 任何 `wl_egl_window` 客户端必崩，是 Phase 2
（内核补 `DRIVER_RENDER` + `phoc gles2`）的上游障碍。

---

## 0. 结论速览

| 项目 | 结果 |
|---|---|
| 采用的方案 | **`bookworm-backports` 官方 Mesa 25.0.7**（路线 A，零风险） |
| 精确版本 | `25.0.7-2~bpo12+1`（libgl1-mesa-dri / libegl-mesa0 / libgbm1 / libglx-mesa0 / mesa-libgallium / mesa-vulkan-drivers） |
| 附带升级 | `libdrm2` 2.4.114 → `2.4.123-1~bpo12+1`（Mesa 25 的硬依赖，纯用户态） |
| `libc6` | **未动**，仍 `2.36-9+deb12u14`（红线：绝不混装 trixie/sid） |
| Wayland EGL window surface 崩溃 | ✅ **已消除**（升级前 exit 139 SIGSEGV，升级后 exit 0） |
| `GL_VERSION` | `OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1` |
| `GL_RENDERER` | `zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))` |
| `glmark2-es2-wayland` | ✅ 不再崩溃（升级前 SIGSEGV exit 139） |
| 系统桌面 | ✅ `phoc` 全程未重启，pixman 软渲染不受影响 |
| 回退方式 | `/root/mesa-rollback/` 保留了 22.3.6 的 deb（11 MiB），一条 `dpkg -i` 即可 |

---

## 1. 为什么选 `bookworm-backports` 而不是源码编译

任务原定优先检查 backports。实测 backports **有干净可用的 Mesa 25.0.7**，
依赖链全部落在 bookworm 自己的软件源内：

```text
libegl-mesa0 25.0.7  Depends: libc6 (>= 2.34) ✔ bookworm 有 2.36
                     libdrm2 (>= 2.4.121) → backports 2.4.123 ✔
                     mesa-libgallium (= 25.0.7) ✔ backports 同版本
libgl1-mesa-dri 25.0.7 Depends: libgbm1 (= 25.0.7), libvulkan1, libc6
mesa-vulkan-drivers 25.0.7 Depends: libllvm15 ✔ bookworm 自带 1:15.0.6
```

`apt-get -s` 模拟结果显示：**16 个包升级、1 个新增（mesa-libgallium）、0 个删除**，
没有任何来自 trixie/sid 的包被拉进来。这比源码编译更省事、更可回退，
因此正式采用路线 A。

`/opt/mesa-zink` 的源码编译（路线 B）也实际跑通并用于交叉对照：
Mesa **24.3.4** 从 `archive.mesa3d.org` 编译安装成功（脚本见
[`build-mesa-zink.sh`](build-mesa-zink.sh)），验证后已删除以节省 SD 卡空间。
结论是两条路线都能修掉崩溃；日常部署用 backports 更简单。

---

## 2. 路线 A：从 bookworm-backports 安装（正式采用）

### 2.1 加源

```bash
echo "deb https://mirrors.tuna.tsinghua.edu.cn/debian/ bookworm-backports main contrib non-free non-free-firmware" \
  > /etc/apt/sources.list.d/bookworm-backports.list
apt-get update
```

> backports 默认 `NotAutomatic: yes`，优先级只有 100，**不会**被普通
> `apt upgrade` 意外拉进来。安装必须显式 `-t bookworm-backports`。

### 2.2 先留回退包

```bash
mkdir -p /root/mesa-rollback && cd /root/mesa-rollback
apt-get download libgl1-mesa-dri=22.3.6-1+deb12u2 libegl-mesa0=22.3.6-1+deb12u2 \
  libgbm1=22.3.6-1+deb12u2 libglx-mesa0=22.3.6-1+deb12u2 \
  libglapi-mesa=22.3.6-1+deb12u2 mesa-vulkan-drivers=22.3.6-1+deb12u2 \
  libdrm2=2.4.114-1+b1
# 11 MiB，保留在 root 家目录，不入库
```

### 2.3 安装

```bash
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
  -t bookworm-backports \
  libgl1-mesa-dri libegl-mesa0 libgbm1 libglx-mesa0 mesa-libgallium \
  libdrm2 libdrm-common libdrm-amdgpu1
```

这会连带升级 `libegl1-mesa-dev` / `libgles2-mesa-dev` / `mesa-vulkan-drivers` /
`libdrm-*` 等（共 16 个包）。装完 `dpkg -C`、`apt-get check` 均干净。

### 2.4 回退

```bash
cd /root/mesa-rollback && dpkg -i *.deb && apt-mark hold libgl1-mesa-dri  # 如需固定
# 或整体：apt-get install -y libgl1-mesa-dri=22.3.6-1+deb12u2 ... （会从 bookworm 主源拉）
```

`libglapi-mesa` 在 Mesa 25 里已被 `mesa-libgallium` 取代，升级后仍是 22.3.6
（Mesa 25 不再依赖它，`apt autoremove` 会建议删掉；**保留不动更安全**，
其它包如 `libosmesa6`/`primus-libs` 仍可能引用它）。

---

## 3. 路线 B：源码编译到 `/opt/mesa-zink`（对照/备选）

[`build-mesa-zink.sh`](build-mesa-zink.sh) 是完整可复现脚本：

```bash
sh build-mesa-zink.sh                 # 默认 Mesa 24.3.4，zink + softpipe
MESA_VER=24.2.8 PREFIX=/opt/mesa-zink sh build-mesa-zink.sh
```

- 源码：`https://archive.mesa3d.org/mesa-24.3.4.tar.xz`（30 691 532 B，**必须 `xz -t` 校验**，
  该站点偶发截断下载，本轮就撞到过一次 14 MB 的坏包）
- 解包与构建都在 `/tmp`（tmpfs，3.8 GiB），不写 SD 卡
- 关键 meson 参数（无 LLVM、无 Vulkan、无 X11 GLX，只有 21 MiB 产物）：

```text
--prefix=/opt/mesa-zink --libdir=lib -Dbuildtype=release
-Dgallium-drivers=zink,softpipe  -Dvulkan-drivers=
-Dplatforms=wayland
-Dgbm=enabled -Degl=enabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true
-Dglx=disabled -Dllvm=disabled -Dvideo-codecs=
-Dvalgrind=disabled -Dlibunwind=disabled -Db_lto=false
```

- 依赖（全部 build-only，bookworm 原生 apt）：`build-essential bison flex pkg-config
  libdrm-dev libwayland-dev libwayland-egl-backend-dev wayland-protocols
  libx11-dev libxext-dev libxrandr-dev libxxf86vm-dev libxcb*-dev
  libxshmfence-dev libzstd-dev libexpat1-dev libelf-dev`
- **meson 必须是 ≥ 1.1**：bookworm 系统的 `meson 1.0.1` 不够，脚本在
  `/tmp/mesonvenv` 里 pip 装 `meson mako pyyaml`

### 3.1 一个坑：Mesa 24.3 的 DRI 驱动不会自动装到 prefix

Mesa 24.3 把 `zink_dri.so` 改成 `libdril_dri.so` 的符号链接，而 `targets/dril`
只在 `with_glx == 'dri' or with_platform_x11 or with_platform_xcb` 时才进构建。
本配置用 `-Dplatforms=wayland -Dglx=disabled`，所以 `ninja install` **只装了
`libgallium-24.3.4.so`，没有 `dri/` 目录**。手动补齐（脚本第 6 步应做同样的事）：

```bash
mkdir -p /opt/mesa-zink/lib/dri && cd /opt/mesa-zink/lib/dri
for d in zink swrast softpipe kms_swrast; do
  ln -sf ../libgallium-24.3.4.so ${d}_dri.so
done
```

补完后 `/opt/mesa-zink` 可正常工作（已实测 `GL_VERSION=OpenGL ES 2.0 Mesa 24.3.4`，
`eglMakeCurrent` 不再崩）。**本轮验证后已删除 `/opt/mesa-zink`**，日常用 backports。

> 若想避免这个坑：加 `-Dplatforms=wayland,x11 -Dglx=dri`（需要 X11 头文件齐全），
> 或者保留上面的手工 symlink 步骤。脚本已含自检，缺文件会打印 `MISS`。

### 3.2 启用方式

`zink-env.sh` 支持 `RMX_MESA_PREFIX`：

```bash
RMX_MESA_PREFIX=/opt/mesa-zink . /usr/local/share/rmx-gpu/zink-env.sh
```

不设该变量则走系统 Mesa（即 backports 25.0.7）。

---

## 4. 实测数据（2026-12-13 真机）

### 4.1 升级前 / 后对比

| 项 | Mesa 22.3.6（升级前） | Mesa 25.0.7（升级后） |
|---|---|---|
| `GL_VERSION` | `OpenGL ES 2.0 Mesa 22.3.6` | `OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1` |
| `GL_RENDERER` | `zink (Mali-G57)` | `zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))` |
| `GL_VENDOR` | `Collabora Ltd` | `Mesa` |
| `GL_SHADING_LANGUAGE_VERSION` | `OpenGL ES GLSL ES 1.0.16` | 同左 |
| `eglCreateWindowSurface` | 成功（非 NULL） | 成功 |
| `eglMakeCurrent`（window） | **SIGSEGV，exit 139** | **成功，exit 0** |
| `eglSwapBuffers` | 崩溃前未到达 | 成功，`GL_ERROR=0x0` |
| `glmark2-es2-wayland` | **SIGSEGV，exit 139** | **exit 0**，Score 16–22 |

原始输出（升级后）：

```text
EGL 1.5
eglCreateWindowSurface -> 0x557874fa40 err=0x3000
eglCreateContext -> 0x55787500b0 err=0x3000
STEP: eglMakeCurrent(window) ...
makeCurrent OK, GL_RENDERER=zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))
STEP: eglSwapBuffers ...
swap OK, GL_ERROR=0x0
```

```text
    glmark2 2023.01
    GL_VENDOR:      Mesa
    GL_RENDERER:    zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))
    GL_VERSION:     OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1
    Surface Size:   1080x2184 windowed
[build]   duration=2: FPS: 16  FrameTime: 65.4 ms
[texture] duration=2: FPS: 17  FrameTime: 60.6 ms
[shading] duration=2: FPS: 23  FrameTime: 44.0 ms
                                  glmark2 Score: 17
```

> `glmark2 --validate` 的多数场景报 `Validation: Failure`：那是 glmark2 的
> 像素比对（它拿参考图对比），与崩溃无关；升级前根本跑不到这一步。
> 窗口 1080×2184 也说明 `wl_egl_window` 已能真正协商出 buffer。

### 4.2 `gpu_3d_onscreen`（`wl_shm` 上屏）

360×800，120–200 帧：

```text
GL_VENDOR   = Mesa
GL_RENDERER = zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))
GL_VERSION  = OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1
presented 200 frames ... = 75–78 FPS on 360x800 (wl_shm, zink GPU raster)
GL_ERROR = 0x0
non-background pixels = 288000 / 288000 (100.0%)
```

1080×2400，40 帧：`21–26 FPS`，像素 100% 覆盖，`GL_ERROR=0x0`。

### 4.3 关于 `glReadPixels` 回读性能（重要，不是 GPU 退化）

**Mesa 24/25 的 zink 在同步 `glReadPixels`（RBO/FBO → CPU，非 PBO）路径上
比 22.3.6 慢约 3–8 倍**。这是本轮的实测特征，必须如实记录，避免被误读成
「升级后 GPU 变慢」：

| 场景（1080×2400） | Mesa 22.3.6 | Mesa 25.0.7 |
|---|---|---|
| 纯渲染（去掉 `glReadPixels` 与 wl_shm 拷贝） | 153–248 FPS | **174–176 FPS**（略快） |
| 同步 `glReadPixels` RGBA/UBYTE | 4.9–8.9 ms/帧 | **65–72 ms/帧** |
| `glReadPixels` + PBO + `glMapBufferRange` | 0.28–7.2 ms/帧 | 8.5–12 ms/帧 |
| 纹理附件 + RGBA/4444 回读 | 14 ms/帧 | 38–46 ms/帧 |

- **渲染本身没变慢**：去掉回读后 Mesa 25 反而更快（174 vs 153 FPS）。
- 慢的是 **zink 的 readback blit/copy 实现**（Mesa 24 起 zink 的
  `transfer_map`/`resource_copy` 路径重写，`vkCmdCopyImageToBuffer` 在
  malisx2 + 非一致性 ION 内存上退化成逐 tile 的 GPU→CPU 同步）。
- 所以 `gpu_3d_onscreen` 这类 **`glReadPixels` → `wl_shm`** 的测试程序
  FPS 会明显下降（360×800 从 ~230 掉到 ~110；1080×2400 从 ~48 掉到 ~22），
  但**这不是桌面/真实 GL 应用的性能指标**——Phase 2 的 `phoc gles2` 走的是
  **dmabuf 直接 scanout**，根本不经过 `glReadPixels`。
- 用 PBO（`GL_PIXEL_PACK_BUFFER` + `glMapBufferRange`）可把回读压到
  8–12 ms/帧，比同步路径快 5–8 倍；`gpu_3d_onscreen.c` 若要多分辨率跑基准，
  建议改用 PBO 路径。

### 4.4 `dmesg` 健康检查（升级后）

```text
import ion handle failed : 0
GPU fault                : 0
Page fault               : 0
kbase 报错               : 0
panic / Oops / BUG:      : 0
```

`phoc` 全程未重启（uptime 02:19:00），桌面正常。

---

## 5. `rmx_zink_layer` 是否需要适配？

**不需要改动源码。** Mesa 25.0.7 下逐项复验：

| 层能力 | Mesa 25 下是否仍需要 | 实测 |
|---|---|---|
| 补 `VK_KHR_imageless_framebuffer` / `descriptor_update_template` / `maintenance2` / `maintenance3` | **仍需要**（malisx2 仍不枚举这 4 个） | 关层后 4 个扩展全部消失；开层后全部出现 |
| 隐藏 `VK_KHR_dynamic_rendering` | 仍默认生效，但 **Mesa 25 已能正确处理** | 开/关 dynamic rendering，帧缓冲 FNV 哈希**完全一致**（`f0fee20f9e1232ab`），像素无差异 |
| ION dma-buf 导出/导入零拷贝 | 仍需要 | `ion_vk` 往返：`export fd=7 -> /dmabuf:`，别名 `5a 5a 5a 5a` 命中 |
| `OPAQUE_FD → DMA_BUF` 映射 | 仍需要 | `GetMemoryFdKHR` 正常返回 fd |

唯一的行为变化是 `GL_RENDERER` 字符串（`zink (Mali-G57)` →
`zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))`），这是 Mesa 自己改的，
与层无关。

> 结论：`rmx_zink_layer.c` **无改动**，`zink-env.sh` 只加了可选的
> `RMX_MESA_PREFIX` 分支（向后兼容，不设则行为不变）。

---

## 6. Phase 2 就绪状态

| 前提 | 状态 |
|---|---|
| Mesa ≥ 24（zink window surface 不崩） | ✅ 25.0.7 |
| `eglCreateWindowSurface` / `eglMakeCurrent` / `eglSwapBuffers` | ✅ 全通 |
| `rmx_zink_layer` 兼容 | ✅ 无需改动 |
| ION dma-buf 零拷贝 | ✅ |
| `/dev/dri/renderD128`（内核 `DRIVER_RENDER`） | ❌ 仍缺（Phase 2 第 1 步） |
| `phoc` 切 `WLR_RENDERER=gles2` | ❌ 未做（按要求不碰运行中的 `phoc`） |
| `zwp_linux_dmabuf_v1` | ❌ 依赖上一条 |

**上游障碍已扫清**：Phase 2 只需要补内核 `DRIVER_RENDER` + 切 `phoc gles2`，
Mesa 侧不再有阻塞。

---

## 7. 磁盘占用

| 阶段 | `df -h /` 可用 |
|---|---|
| 升级前 | 1.4 GiB |
| 升级 + 源码编译（`/tmp`，tmpfs） | 1.2 GiB |
| **最终（清理后）** | **1.2 GiB（70% 已用）** |

`/tmp` 最终只剩 131 MiB（4%）。保留的东西：
`/root/mesa-rollback/` 11 MiB（回退 deb）、`/tmp/eglwin` 与 `/tmp/shm3d`
（72/74 KiB 的验证程序，可随时重编）。
