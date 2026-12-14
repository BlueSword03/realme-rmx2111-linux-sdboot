# GPU Phase 3 — 应用生态实机验证报告（WebGL / mpv / 中文输入法）

> **测试日期**：2026-12-13  
> **测试环境**：realme V5（RMX2111 / MT6853 / Mali-G57 MC3）· 内核 `4.14.186 #13`（`rmx_drm_render=1` + 非阻塞 `init.c`）· Debian 12 `bookworm` arm64 · Mesa `25.0.7-2~bpo12+1` · `malisx2` 0.7.0 · `phoc` 0.24（`WLR_RENDERER=gles2` + `librmx_dmabuf_sync.so` + 缩略图 LINEAR 补丁）

---

## 一、结果总览

| 测试项 | 状态 | 核心结论 |
|---|---|---|
| **浏览器 WebGL（Firefox ESR `153.9.0esr`）** | ✅ **硬件加速跑通** | 原生 Wayland（`MOZ_ENABLE_WAYLAND=1` + `zink-env.sh`）：**WebGL 1.0 实测 53.0 FPS**，`VENDOR: Mesa/Mozilla`，`RENDERER: Mali-G51, or similar`（Firefox 对硬件 Mali-G57 via Zink 的反指纹归类，非 `llvmpipe`） |
| **`mpv` 视频渲染（1080p `yuv420p`）** | 🟡 **Zink 通路可跑但实用推荐 `wlshm`** | `--vo=gpu --gpu-context=wayland --gpu-api=opengl` 可正常初始化 Zink/Mali-G57 且显著降 CPU（`user` 降约 70%）、`phoc` fd 零泄漏，但 1080p 帧率仅 **8.1–9.1 FPS** 且截屏画面呈黑帧；`--vo=wlshm` 可达 **32.5–36.2 FPS**；`--gpu-api=vulkan` 暂不可用 |
| **Phosh 触屏中文输入法** | 🟡 **暂缺轻量触屏闭环方案** | `squeekboard` 原生内置布局无中文拼音；`fcitx5` + `fcitx5-pinyin` + GTK3 在 Debian 12 需 46 包 / **476.5 MiB**；轻量 `ibus` 已实装验证，但 Debian 12 上 `squeekboard` 与 `ibus` 候选框协同仍不完善 |
| **稳定性与空间** | ✅ **正常** | 全程 `phoc` fd 稳在 `54–56`（零泄漏），`dmesg` 无 GPU fault / panic；安装 `firefox-esr` 与 `ibus` 后 `/` 仍余 **793 MiB**（80% 已用） |

---

## 二、分项实测详情

### 1. 浏览器 WebGL（Firefox ESR `153.9.0esr`）

- **安装**：`apt-get install --no-install-recommends firefox-esr`（新增 `firefox-esr` + `libevent-2.1-7`，清缓存后 `/` 余 960 MiB）。
- **运行方式**：在真实 Phosh `gles2` 会话下加载 `/usr/local/share/rmx-gpu/zink-env.sh` 并导出 `MOZ_ENABLE_WAYLAND=1`，加载本地自包含 WebGL 测试页（不依赖外网）。
- **实测结果**：
  - 上下文：`WebGL 1.0` 创建成功并正常出画（纯绿/蓝色测试画布均肉眼核验通过）；
  - 帧率：**53.0 FPS**；
  - 渲染器：`VENDOR = Mesa / Mozilla`，`RENDERER = Mali-G51, or similar`，`UNMASKED_RENDERER_WEBGL = Mali-G51, or similar`（Firefox 隐私反指纹对 Mali Valhall via Zink 的归类名称，非软件 `llvmpipe`）；
  - 说明：关闭 `resistFingerprinting` 对照后渲染器名称一致、画布渲染正常。
- **附注**：`epiphany-browser`（WebKitGTK 4.1）在当前无 `gnome-keyring`/secret service 与 DRI2 环境下出现 `libEGL warning: DRI2: failed to create screen`，因此推荐日常浏览器优先使用 **`firefox-esr`**（原生 Wayland）。

---

### 2. `mpv` 视频渲染（`wlshm` vs `gpu+opengl` vs `gpu+vulkan`）

测试源：`av://lavfi:testsrc2=size=1920x1080:rate=30`（`rawvideo 1920x1080 yuv420p`，`--no-audio`）。

| 路径 | 返回码 | 实测速度 / 耗时 | CPU (`user` / `sys`) | `phoc` fd | 结论 |
|---|---|---|---|---|---|
| `--vo=wlshm` | `0` | **32.5–36.2 FPS**（120 帧 `real 3.31s`；长段 `real 8.78s`） | `4.40s / 0.20s`（长段 `14.60s / 0.46s`） | `54 → 56` | **当前日常播放推荐** |
| `--vo=gpu --gpu-context=wayland --gpu-api=opengl` | `0` | **8.1–9.1 FPS**（120 帧 `real 14.4–14.8s`；长段 `real 13.67s`） | `3.53–3.67s / 0.7s`（长段 `4.44s / 0.62s`，**-70% CPU**） | `54 → 54` | Zink/Mali-G57 识别正常、零泄漏，但 YUV 纹理上传/呈现帧率低且截屏呈黑帧，暂不推荐替代 `wlshm` |
| `--vo=gpu --gpu-context=wayland --gpu-api=vulkan` | 非 0 | 未通过 | — | — | 受限于 `malisx2` 扩展与 WSI 路径，暂不可用 |

---

### 3. Phosh 触屏中文输入法评估

- **`squeekboard` 现状**：检查其内置资源布局，仅含拉丁、斯拉夫、泰文、希伯来等键盘布局，**不含中文拼音/五笔布局**。
- **`fcitx5` 方案体积评估**：`apt-get -s install --no-install-recommends fcitx5 fcitx5-pinyin fcitx5-frontend-gtk3` 需下载 171.6 MiB、安装 **476.5 MiB（46 个包）**，在 4090 MiB FAT32 兼容 ext4 镜像上空间成本偏高，本轮未强装。
- **`ibus` 实测**：实装了 `ibus` + `wtype`（装完后 `/` 剩余 **793 MiB**，80% 已用），但 Debian 12 的 Phosh 0.24 / `squeekboard` 触屏虚拟键盘与 `ibus` 候选词条协同仍存在协议缺口，暂无法做到开箱即用的纯触屏拼音选词。
- **后续建议**：
  - 外接蓝牙/USB 键盘场景可启用 `fcitx5` + `fcitx5-pinyin`（配合 Wayland `text-input-v3`）；
  - 纯触屏中文输入建议后续评估 `maliit-keyboard` 或升级更高版本 Phosh / `phosh-osk-stub` 生态。

---

## 三、稳定性与遗留记录

- 全程实测中 `phoc gles2` 存活稳定，fd 维持在 `54–56`，无泄漏、无重启；`dmesg` 零 GPU fault / 零 panic。
- 注：本轮宿主机 `/tmp/` 中的临时测试截图已在宿主机重启后自动清空，关键数据与渲染器字符串均由实机日志及截图肉眼核验后如实记录于本文。
