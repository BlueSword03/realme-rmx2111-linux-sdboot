# linux_port-sdboot

realme V5（RMX2111 / MT6853 / 天玑 720）的 **SD 卡无损双系统 Linux** 移植仓库。

不碰 UFS 系统/数据分区，通过 **32 MiB `boot` 分区一键切换**在 **Android 13** 与 **SD 卡 Debian 12 + Phosh 移动 Linux 桌面**之间自由往返（同时保留早期 Alpine 静态图形栈与工具链）。

> **完整硬件与子系统支持清单、守护进程架构与下一阶段 GPU 3D 加速规划**：见 [HARDWARE_MATRIX.md](HARDWARE_MATRIX.md)

---

## 当前状态总览（`debian` 分支 · 2026-12-20）

| 能力 | 状态 | 说明 |
|---|---|---|
| **内核与启动链** | ✅ | 自编内核构建 **`#13`**（`4.14.186-by-sanba-coolapk@sanba`，`CONFIG_VT=y` + `KVM` + `DRIVER_RENDER` + cmdline 隔离）；源码含 **10 项 SD-Boot 补丁**（`#1–#5` @ `8dcf558cb`、`#6–#9` @ `8dddbad10`、`#10` @ `d9c2c9222`）+ KVM 线独立补丁（`8156faa45`，不计入 10 项），均已入内核仓库版本控制，详见 [kernel/README.md](kernel/README.md)。ramdisk `init.c` 已改为非阻塞串口（`caa73d6`），**实机支持完全拔线冷启直达桌面** |
| **Android 13 ↔ Debian 12 双系统切换** | ✅ | 双端一键切换工具链（[boot-switch/README.md](boot-switch/README.md)），32 MiB 全量 SHA256 校验；**v1.3**（`4d3e029`，`rmx2111-boot-switch-v1.3.tar.gz`）已封装内核 `#13` + 非阻塞 `init.c`（`boot_linux.img` = `83657f74…`）、Android Material Design 3 APK（~9.5 MiB）与修复文字重影后的 Linux GTK3 脚本 |
| **Debian 12 (`bookworm`, `arm64`) + Phosh 0.24** | ✅ | 4090 MiB FAT32 兼容 ext4 rootfs（`sdboot/out/debian.ext4` 已重打包对齐，含全部最新 overlay）、`phoc` 0.24 (`WLR_RENDERER=gles2`) 绑 A76 大核、XWayland、`squeekboard`、GNOME Settings 43.6（关于设备完整显示处理器 `MediaTek Dimensity 720 (MT6853) × 8` 与显卡 `Mali-G57`）、完整中英双向切换与简体中文化（`rmx-localed` + `AccountsService`） |
| **显示、背光、DPMS、高刷与触屏中文输入** | ✅ | 原生 DRM/KMS 1080×2400，[rmx-refresh-rate](sdboot/debian_src/usr/local/bin/rmx-refresh-rate) 支持 **60/90Hz 热切换与持久化**（VBLANK 实测 60.23/90.34 Hz）；标准背光 + 自动亮度、真硬件 DSI 息屏/亮屏、Novatek 触屏；内置 [rmx-zh-osk](sdboot/debian_src/usr/local/bin/rmx-zh-osk) 纯触屏智能拼音软键盘（`GtkLayerShell` + `libpinyin` + `wtype`） |
| **无线网络（Wi-Fi + 蓝牙 5.2 + USB RNDIS）** | ✅ | 2.4G/5G 80MHz Wi-Fi（NetworkManager，5 GHz 80 MHz 链路协商速率 390 Mbps，非 iperf 吞吐）、蓝牙 5.2（`/dev/stpbt` ↔ `/dev/vhci` + BlueZ + A2DP + `rmx-rfkill-daemon`）、USB RNDIS/串口共存 |
| **GPS/北斗定位 & 硬件 FM 收音机** | ✅ | **零内核补丁打通**（2026-12-20）：隔离 64 位 `mnld`（[gnss/README.md](gnss/README.md)）+ [rmx-gnss](sdboot/debian_src/usr/local/bin/rmx-gnss) 桥接标准 NMEA 0183 `/dev/rmx-gnss`（GPS/北斗/GLONASS/Galileo/QZSS 全星座）；[rmx-fm](sdboot/debian_src/usr/local/bin/rmx-fm) 驱动 MT6631 `/dev/fm`（`0x6631` + `CONNSYS_I2S → PipeWire` 实时播放） |
| **音频（扬声器 / 麦克风 / 3.5mm 耳机 / 蓝牙）** | ✅ | ALSA UCM2（`mt6853-mt6359`）+ PipeWire/WirePlumber + `rmx-jack-daemon` 3/4 段耳机自动热切换 + `mpv` 热切换播放 |
| **传感器、震动与手电筒** | ✅ | `rmx-sensor-proxy` 桥接 `/dev/hf_manager`（四方向自动旋转 + 环境光自动亮度 + 倾斜补偿指南针 + 距离传感器）、`feedbackd` 线性马达震动、MT6360 后置手电筒 |
| **电源、电池与深度休眠 (MTK SPM)** | ✅ | `oplus_charger.std_psy=1` 标准 Linux ABI + `upower` + `rmx-lowbatt-guard` 低电安全关机；**零内核补丁打通真硬件休眠**（`loginctl suspend` / `rtcwake` 实测进入 `[SPM] Suspended`），支持 **实体电源键 (`pwrkey`) 与 RTC 双路唤醒**，[50-rmx-sleep](sdboot/debian_src/lib/elogind/system-sleep/50-rmx-sleep) 挂起前 DPMS 熄屏消除解锁闪烁；**3 分钟拔线实测待机 ~60 mA（~1.2%/h，较仅息屏 ~147 mA 降 2.5×）** |
| **GPU 3D 硬件加速 (Mali-G57)** | ✅ | **Phase 2 完成 & Phase 3 应用实测完成**（内核 `#13`）：`rmx_drm_render=1` 开启 `/dev/dri/renderD128`，`phoc` 以 `WLR_RENDERER=gles2` 作为默认桌面（含 `gpu/zink_sync_shim/` fd 泄漏修复、`0003` 缩略图 LINEAR 补丁与运行期自动回退 `pixman` 守护）；Phase 3 实测 **Firefox ESR `153.9.0esr` WebGL 1.0 @ 53.0 FPS**（硬件 Mali-G57 via Zink）。详见 [gpu/README.md](gpu/README.md) 与 [gpu/PHASE3_REPORT.md](gpu/PHASE3_REPORT.md) |
| **硬件视频编解码 & `mpv` 硬件渲染** | ✅ | **零内核补丁打通**（2026-12-20）：极简隔离 32 位 Bionic `vpud`（`/opt/rmx-vcu` + `librmx_vpud_props.so` 关 UFO）+ `librmx_v4l2_ion.so`（MMAP↔ION DMABUF + MM21 16×32 解块 + `H265`↔`HEVC` 映射 + FFmpeg 5.1 `POLLERR` 修复），实测 `ffmpeg` **1080p H.264 4.50× / HEVC 5.34× 硬解**、**720p H.264 3.53× / HEVC 5.83× 硬编**；[rmx-mpv](sdboot/debian_src/usr/local/bin/rmx-mpv) + `mpv.desktop` 集成硬件解码与 **原生 Mali-G57 Vulkan GPU 渲染**，1080p HEVC 达 **35.6 fps / CPU 降 81%**（详见 [vcodec/README.md](vcodec/README.md)） |
| **USB 双角色 / OTG 模式切换** | ✅ | **零内核补丁实机验收通过**（2026-12-20）：`init` 自动挂载 `configfs` 暴露 `g1`，[rmx-usb-mode](sdboot/debian_src/sbin/rmx-usb-mode) 与 Phosh [USB 模式切换](sdboot/debian_src/usr/local/bin/rmx-usb-mode-gui) GTK3 应用支持 Gadget ↔ OTG Host (5V Boost + xHCI) ↔ 仅充电切换、60s 自动回退保护与 OTG Host `elogind` 防休眠锁；实机验证 USB 声卡（`usb 1-1` + `snd_usb_audio` + PipeWire）即插即用、拔出/超时自动无损回退 RNDIS+ACM |
| **ARM64 KVM 硬件虚拟化** | ✅ | `/dev/kvm`（EL2，API 12，8 vCPU）支持 `kvm` 组普通用户免 root 运行，[test-kvm.py](sdboot/tools/test-kvm.py) 实机验证 EL2 AArch64 客户机执行与 `KVM_EXIT_MMIO` 写回通过 |

---

## 目录结构

```text
linux_port-sdboot/
├── README.md                   本文件
├── HARDWARE_MATRIX.md          最新整机硬件功能矩阵、守护进程清单与 GPU 加速路线图
├── boot-switch/                Android 13 ↔ Debian 12 双端一键切换工具链与 APK
│   ├── README.md
│   ├── prepare-images.sh       生成统一 32 MiB boot_android.img / boot_linux.img + SHA256SUMS
│   ├── deploy-android.sh       ADB 部署 Android 侧 BootSwitch APK 与镜像
│   └── deploy-linux.sh         SSH / 离线包部署 Linux 侧切换工具与桌面图标
├── kernel/                     4.14.186 内核 10 项补丁文档、构建脚本与工具链封装
│   ├── README.md               补丁 #1–#10 提交号与核对方法（另附 KVM 线 mmio.c 说明）
│   ├── build-kernel.sh         Clang 20 交叉编译内核脚本
│   └── toolchain/              aarch64-linux-android-gcc 兼容封装
├── sdboot/                     SD 卡启动链与 rootfs 构建
│   ├── build.sh                构建 boot_sdboot*.img
│   ├── flash.sh                boot 分区刷入与校验回滚脚本
│   ├── mkdebian.sh             Debian 12 (bookworm arm64) 4090 MiB rootfs 镜像构建脚本
│   ├── mkalpine.sh             早期 Alpine 3.20 (musl) rootfs 构建脚本（保留兼容）
│   ├── debian_src/             Debian 12 运行时 overlay：
│   │   ├── init                PID 1 初始化脚本（网络/蓝牙/触控/震动/传感器/桌面）
│   │   ├── sbin/               start-phosh、rmx-cpuinfo-bind、rmx-brightness-daemon、
│   │   │                       rmx-session-daemon、rmx-localed、rmx-bt-bridge、
│   │   │                       rmx-rfkill-daemon、rmx-jack-daemon、rmx-haptics-bridge、
│   │   │                       rmx-sensor-proxy、rmx-torch、rmx-lowbatt-guard、fix-touch-abs 等
│   │   ├── etc/                udev / polkit / elogind / NetworkManager / dbus / bluetooth / sudoers 配置
│   │   ├── lib/elogind/        system-sleep 挂起前 DPMS 熄屏与日志钩子（50-rmx-sleep）
│   │   └── usr/                ALSA UCM2 (mt6853-mt6359)、简体中文化 (.mo/.po)、GUI 工具与桌面入口
│   ├── tools/                  rootfs overlay 重打包、基线固化与辅助脚本
│   ├── bench/                  CPU 亲和性与性能基准测试脚本
│   ├── init.c                  ramdisk 自建 init（非阻塞 USB 串口 + SD 扫描 + loop + switch_root）
│   ├── wmt-init.c              MT6853 CONSYS/WMT 初始化与 patch 守护进程
│   ├── rndis-host.sh           宿主机 USB RNDIS 网卡配置脚本
│   └── build/, out/            构建产物（不入库）
├── gpu/                        GPU Phase 1/2/3：rmx_zink_layer + ION 版 vulkan-wsi-layer + 补丁、phoc 构建与实测报告
│   ├── README.md               拉取 / 编译 / 安装 / Phase 1–3 实机验收数据
│   ├── PHASE3_REPORT.md        Phase 3 应用生态实测报告（Firefox WebGL / mpv / 中文输入法）
│   ├── mesa/                   Mesa 22.3.6 → 25.0.7 升级记录 + 隔离前缀构建脚本
│   ├── zink_sync_shim/         4.14 dma-buf fd 泄漏修复 LD_PRELOAD shim
│   ├── phoc/                   phoc 0.24 缩略图 LINEAR 补丁构建脚本
│   ├── install.sh              一键安装（udev + 层 + ICD + zink-env）
│   ├── rmx_zink_layer/         兼容层源码、manifest、exports.map、build.sh
│   ├── vulkan-wsi-layer/       MTK ION 版构建脚本与上游拉取说明
│   ├── patches/                wsialloc → /dev/ion 与 phoc 补丁
│   ├── config/                 udev 规则、malisx2 ICD manifest
│   └── test/                   ION / Vulkan 零拷贝 / 3D 上屏测试与截图
├── vcodec/                     MT6853 硬件视频编解码（V4L2 M2M + 隔离 Bionic vpud）
│   ├── README.md               架构说明、提取构建步骤与 H.264/HEVC 实测数据
│   ├── extract-vcu.py          从本地 Android 离线镜像提取极简 /opt/rmx-vcu（不入库闭源二进制）
│   ├── vpud_props_shim/        32 位 ARM Bionic 属性覆盖 shim（关闭 UFO 压缩）
│   └── v4l2_ion_shim/          64 位 V4L2 MMAP→ION DMABUF + MM21 解块 + H265/HEVC + POLLERR shim
├── gnss/                       GPS / 北斗多星座 GNSS（隔离 64 位 Bionic mnld + NMEA 桥接）
│   ├── README.md               架构说明、提取构建步骤与 NMEA 验收记录
│   ├── extract-gnss.py         从本地 Android 离线镜像提取极简 /opt/rmx-gnss（不入库闭源二进制）
│   └── mnld_props_shim/        64 位 Bionic 属性 shim（connsys/nvram/chipid）
├── gfx/                        静态图形栈（Alpine 面板 / X11 桥接 / 16 个 WMT 固件 / 字体）
└── archive/v1-known-good/      早期 v1 静态图形栈二进制基线快照（含 SHA256SUMS）
```

---

## 常用构建与运维命令

### 1. 重建 Debian 12 rootfs 镜像（含全部 overlay）

```bash
# 仅同步 overlay 并重打包 4090 MiB ext4 + .gz 镜像（保留已有 rootfs 包）
bash sdboot/mkdebian.sh --overlay && bash sdboot/mkdebian.sh --image

# 宿主机配置 USB RNDIS 连接手机（192.168.42.1 <-> 192.168.42.2）
sudo bash sdboot/rndis-host.sh setup
```

### 2. 双系统内核镜像同步（更新内核后）

```bash
cd boot-switch
bash prepare-images.sh
# Android 侧（连上 adb）
bash deploy-android.sh
# Linux 侧（连上 USB RNDIS 或 Wi-Fi SSH）
bash deploy-linux.sh --ssh root@192.168.42.2
```

### 3. 手机端常用自检命令

```bash
# 传感器一键读取（加速度/陀螺仪/磁力计/环境光/距离）
sudo /sbin/rmx-sensor-proxy --probe

# 手电筒控制
rmx-torch on | off | toggle | status

# 切换/重启 Phosh 桌面
sudo /sbin/start-phosh

# 双系统切换（CLI）
sudo /usr/local/sbin/boot-switch to-android
```

---

## 关键硬件参数与内核约定

| 项目 | 参数 / 约定 |
|---|---|
| 内核 cmdline 开关（`#13`） | `oplus_charger.std_psy=1`（标准电源 ABI）、`leds_mtk_disp.std_bl=1`（标准背光类）、`rmx_linux_dpms=1`（真硬件息屏与触屏唤醒恢复）、`rmx_drm_render=1`（按需开启 `DRIVER_RENDER` → `/dev/dri/renderD128`，补丁 `#10`） |
| 显示 | DRM `card0`，`DSI-1` 1080×2400 @60/90Hz，scale 3.0，屏蔽 `Writeback-1/2` |
| 背光 | `/sys/class/backlight/lcd-backlight/brightness`（上限 `4095`，软件保底 `40` 防黑屏） |
| 触摸 | `/dev/input/event2`（`touchpanel`），需 `fix-touch-abs` + `61-rmx2111-touch.rules` 修正 `ABS_MT_WIDTH_MAJOR` |
| 按键 | `/dev/input/event1`（`mtk-kpd`，`KEY_POWER=116`、`VOL_DOWN=114`、`VOL_UP=115`） |
| 耳机检测 | `/dev/input/event0`（`ACCDET`，3 段上报 `SW_HEADPHONE_INSERT`，4 段上报 `SW_MICROPHONE_INSERT`） |
| 传感器 | MTK Sensor 2.0 `/dev/hf_manager`（`mtk_nanohub`：`lsm6dsm` + `mmc5603` + `stk33502`），状态见 `/proc/hf_manager` |
| 手电筒 | MT6360 `/dev/flashlight`（关闭 fd 时内核自动熄灭，需由 `rmx-torch` 后台驻留持有 fd） |
| 无线 | Wi-Fi `wmt-init` + `gen4m`；蓝牙 `/dev/stpbt` ↔ `/dev/vhci`（`rmx-bt-bridge`） |
| 网络 | USB RNDIS `192.168.42.2`（`enx021122334466` / metric 1000）与 Wi-Fi（metric 600）共存 |
| GPU | `/dev/mali0`（Mali-G57 MC3，`mali valhall r32p1-01eac0`，JM `11.31`）+ `/dev/dri/renderD128`（内核 `#13`）；malisx2 Vulkan 1.3，Mesa 25.0.7 zink；`phoc gles2` 已作为默认桌面（`WLR_DRM_NO_MODIFIERS=1` + phoc 缩略图 LINEAR 补丁），`glmark2-es2-wayland` Score 485，`vkcube-wayland` fd 稳定。见 [gpu/README.md](gpu/README.md)、[gpu/mesa/README.md](gpu/mesa/README.md) |
| 内存 | 7579 MB 总量 |

---

## 延伸阅读

- [HARDWARE_MATRIX.md](HARDWARE_MATRIX.md) — 完整硬件功能矩阵与下一阶段规划
- [gpu/README.md](gpu/README.md) — Mali-G57 GPU 3D 硬件加速（Phase 1 / Phase 2）完整部署与验收记录
- [gpu/PHASE3_REPORT.md](gpu/PHASE3_REPORT.md) — GPU Phase 3 应用生态实测报告（Firefox WebGL / mpv / 中文输入法）
- [vcodec/README.md](vcodec/README.md) — MT6853 硬件视频编解码（H.264/HEVC 硬解与硬编）架构与实测报告
- [boot-switch/README.md](boot-switch/README.md) — Android 13 ↔ Debian 12 双系统切换设计与安全校验说明
- [kernel/README.md](kernel/README.md) — 4.14.186 内核源码 10 项补丁清单与交叉编译说明
