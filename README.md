# linux_port-sdboot

realme V5（RMX2111 / MT6853 / 天玑 720）的 **SD 卡无损双系统 Linux** 移植仓库。

不碰 UFS 系统/数据分区，通过 **32 MiB `boot` 分区一键切换**在 **Android 13** 与 **SD 卡 Debian 12 + Phosh 移动 Linux 桌面**之间自由往返（同时保留早期 Alpine 静态图形栈与工具链）。

> **完整硬件与子系统支持清单、守护进程架构与下一阶段 GPU 3D 加速规划**：见 [HARDWARE_MATRIX.md](HARDWARE_MATRIX.md)

---

## 当前状态总览（`debian` 分支 · 2026-12-10）

| 能力 | 状态 | 说明 |
|---|---|---|
| **内核与启动链** | ✅ | 自编 `4.14.186-by-sanba-coolapk@sanba #12`（`CONFIG_VT=y` + `KVM` + 9 项补丁，见 [kernel-patches/README.md](kernel-patches/README.md)），cmdline 开关隔离确保原厂 Android 零影响 |
| **Android 13 ↔ Debian 12 双系统切换** | ✅ | 双端一键切换工具链（[boot-switch/README.md](boot-switch/README.md)），32 MiB 全量 SHA256 校验，双端均已同步至 `#12` |
| **Debian 12 (`bookworm`, `arm64`) + Phosh 0.24** | ✅ | 4090 MiB FAT32 兼容 ext4 rootfs（可用 ~1.8 GiB）、`phoc` 0.24 绑 A76 大核、XWayland、`squeekboard`、GNOME Settings 43.6、中英 Locale |
| **显示、背光、DPMS 与多点触控** | ✅ | 原生 DRM/KMS 1080×2400 @60Hz、标准 `/sys/class/backlight/lcd-backlight` + 自动亮度、电源键真硬件 DSI 息屏/亮屏与长按关机菜单、Novatek 触屏全正常 |
| **无线网络（Wi-Fi + 蓝牙 5.2 + USB RNDIS）** | ✅ | 2.4G/5G 80MHz Wi-Fi（NetworkManager，实测 390 Mbps）、蓝牙 5.2（`/dev/stpbt` ↔ `/dev/vhci` + BlueZ + A2DP + `rmx-rfkill-daemon`）、USB RNDIS/串口共存 |
| **音频（扬声器 / 麦克风 / 3.5mm 耳机 / 蓝牙）** | ✅ | ALSA UCM2（`mt6853-mt6359`）+ PipeWire/WirePlumber + `rmx-jack-daemon` 3/4 段耳机自动热切换 + `mpv` 热切换播放 |
| **传感器、震动与手电筒** | ✅ | `rmx-sensor-proxy` 桥接 `/dev/hf_manager`（四方向自动旋转 + 环境光自动亮度 + 倾斜补偿指南针 + 距离传感器）、`feedbackd` 线性马达震动、MT6360 后置手电筒 |
| **电源与电池** | ✅ | `oplus_charger.std_psy=1` 标准 Linux ABI + `upower` + `rmx-lowbatt-guard` 低电安全关机（深度休眠 S3 暂搁置） |
| **GPU 3D 硬件加速 (Mali-G57)** | ⬜ | `/dev/mali0`（`valhall r32p1` JM `11.31`）内核驱动在线，当前走 Pixman/Cairo 软件渲染；下一阶段启动 Phase 0 探路（见 [HARDWARE_MATRIX.md](HARDWARE_MATRIX.md)） |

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
├── kernel-patches/             4.14.186 内核源码 9 项补丁记录（含 #12 cmdline 隔离补丁）
│   └── README.md
├── sdboot/                     SD 卡启动链与 rootfs 构建
│   ├── build.sh                构建 boot_sdboot*.img
│   ├── mkdebian.sh             Debian 12 (bookworm arm64) 4090 MiB rootfs 镜像构建脚本
│   ├── mkalpine.sh             早期 Alpine 3.20 (musl) rootfs 构建脚本（保留兼容）
│   ├── debian_src/             Debian 12 运行时 overlay：
│   │   ├── init                PID 1 初始化脚本（网络/蓝牙/触控/震动/传感器/桌面）
│   │   ├── sbin/               start-phosh、rmx-brightness-daemon、rmx-session-daemon、
│   │   │                       rmx-bt-bridge、rmx-rfkill-daemon、rmx-jack-daemon、
│   │   │                       rmx-haptics-bridge、rmx-sensor-proxy、rmx-torch、
│   │   │                       rmx-lowbatt-guard、fix-touch-abs、display-mode 等
│   │   ├── etc/                udev / polkit / elogind / NetworkManager / dbus / bluetooth 配置
│   │   └── usr/share/          ALSA UCM2 (mt6853-mt6359) 与桌面入口 (.desktop)
│   ├── init.c                  ramdisk 自建 init（USB 串口 + SD 卡扫描 + loop + switch_root）
│   ├── wmt-init.c              MT6853 CONSYS/WMT 初始化与 patch 守护进程
│   ├── rndis-host.sh           宿主机 USB RNDIS 网卡配置脚本
│   └── build/, out/            构建产物（不入库）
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
| 内核 cmdline 开关（`#12`） | `oplus_charger.std_psy=1`（标准电源 ABI）、`leds_mtk_disp.std_bl=1`（标准背光类）、`rmx_linux_dpms=1`（真硬件息屏与触屏唤醒恢复） |
| 显示 | DRM `card0`，`DSI-1` 1080×2400 @60/90Hz，scale 3.0，屏蔽 `Writeback-1/2` |
| 背光 | `/sys/class/backlight/lcd-backlight/brightness`（上限 `4095`，软件保底 `40` 防黑屏） |
| 触摸 | `/dev/input/event2`（`touchpanel`），需 `fix-touch-abs` + `61-rmx2111-touch.rules` 修正 `ABS_MT_WIDTH_MAJOR` |
| 按键 | `/dev/input/event1`（`mtk-kpd`，`KEY_POWER=116`、`VOL_DOWN=114`、`VOL_UP=115`） |
| 耳机检测 | `/dev/input/event0`（`ACCDET`，3 段上报 `SW_HEADPHONE_INSERT`，4 段上报 `SW_MICROPHONE_INSERT`） |
| 传感器 | MTK Sensor 2.0 `/dev/hf_manager`（`mtk_nanohub`：`lsm6dsm` + `mmc5603` + `stk33502`），状态见 `/proc/hf_manager` |
| 手电筒 | MT6360 `/dev/flashlight`（关闭 fd 时内核自动熄灭，需由 `rmx-torch` 后台驻留持有 fd） |
| 无线 | Wi-Fi `wmt-init` + `gen4m`；蓝牙 `/dev/stpbt` ↔ `/dev/vhci`（`rmx-bt-bridge`） |
| 网络 | USB RNDIS `192.168.42.2`（`enx021122334466` / metric 1000）与 Wi-Fi（metric 600）共存 |
| GPU | `/dev/mali0`（Mali-G57 MC3，`mali valhall r32p1-01eac0`，JM `11.31`），待 Phase 0 适配用户态 |
| 内存 | 7579 MB 总量 |

---

## 延伸阅读

- [HARDWARE_MATRIX.md](HARDWARE_MATRIX.md) — 完整硬件功能矩阵与下一阶段 GPU 3D 加速路线图
- [boot-switch/README.md](boot-switch/README.md) — Android 13 ↔ Debian 12 双系统切换设计与安全校验说明
- [kernel-patches/README.md](kernel-patches/README.md) — 4.14.186 内核源码 9 项补丁清单
- [../docs/调研/RMX2111_SD-Boot决策记录.md](../docs/调研/RMX2111_SD-Boot决策记录.md) — 早期硬件实测基线与踩坑决策记录
