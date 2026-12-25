# RMX2111（realme V5 / MT6853）Debian 12 + Phosh 硬件功能矩阵

> **更新日期**：2026-12-20  
> **目标设备**：realme V5（RMX2111 / MT6853 天玑 720 / 8 GB RAM / 1080×2400 90Hz LCD）  
> **运行环境**：SD 卡无损双系统 · 内核 `4.14.186-by-sanba-coolapk@sanba #13`（`CONFIG_VT=y` + `KVM` + `DRIVER_RENDER` + cmdline 隔离）· Debian 12 (`bookworm`, `arm64`, `glibc`) · Mesa 25.0.7 (`bookworm-backports`) · Phosh 0.24 / `phoc` 0.24 (`WLR_RENDERER=gles2`)

---

## 一、整机硬件与子系统支持总表

状态图例：✅ 实机完整可用 ｜ 🟡 部分可用 / 通道已通 ｜ ⏸️ 暂搁置 ｜ ⬜ 未适配 / 受闭源限制

| 类别 | 硬件 / 子系统 | 状态 | 实现方式与实机验收结果 |
|---|---|---|---|
| **启动与存储** | **SD-Boot 无损启动** | ✅ | UFS 系统/数据分区零触碰；仅替换 `boot` 分区 ramdisk，经 `mmcblk0p1` 上 ext4 镜像 `switch_root` 启动。`init.c` 串口已改为 `O_NONBLOCK` + `poll` 非阻塞写（`caa73d6`），**实机确认完全不插 USB 线可直接冷启进桌面**，插线/热插拔时串口与 RNDIS 仍正常。 |
| | **Android 13 ↔ Debian 12 双端一键切换** | ✅ | [boot-switch/README.md](boot-switch/README.md)；Android 侧 APK + 快捷磁贴、Linux 侧桌面图标双向一键切换，32 MiB 刷前/刷后全量 SHA256 校验；**v1.3** 发布包（`rmx2111-boot-switch-v1.3.tar.gz`，`4d3e029`）已封装内核 `#13` + 非阻塞 `init.c`（`boot_linux.img` = `83657f74…`）、Android Material Design 3 APK（`2.0-md3`，~9.5 MiB）与 Linux GTK3 文字重影修复版（`0c69817`）。 |
| | **Rootfs 存储空间** | ✅ | 保持 FAT32（兼容 Android 10–17 零误弹格式化），无损扩容至 **4090 MiB**（可用 ~1.2 GiB，262,144 inodes），`e2fsck` 0 错误；[mkdebian.sh](sdboot/mkdebian.sh) 默认同步为 4090 MiB。 |
| **显示与交互** | **LCD 显示输出 (1080×2400 · 60/90Hz)** | ✅ | MTK DRM/KMS（`/dev/dri/card0` + `/dev/dri/renderD128`）+ `phoc` 0.24 (`WLR_RENDERER=gles2`) / `Phosh` 0.24（绑 A76 大核）+ XWayland + `squeekboard` + GNOME Settings 43.6；支持完整中英双向切换与简体中文化（`073dbf2`）；新增 [rmx-refresh-rate](sdboot/debian_src/usr/local/bin/rmx-refresh-rate) + Phosh 图标 [rmx-refresh-rate-gui](sdboot/debian_src/usr/local/bin/rmx-refresh-rate-gui) 支持 **60 Hz / 90 Hz 无缝热切换与开机持久化**（`DRM_IOCTL_WAIT_VBLANK` 实测 60.23 Hz ↔ 90.34 Hz，DPMS 熄亮屏保持 90.25 Hz）。 |
| | **纯触屏中文智能拼音输入法** | ✅ | **零内核补丁自研上线**（2026-12-20）：[rmx-zh-osk](sdboot/debian_src/usr/local/bin/rmx-zh-osk)（`GtkLayerShell` `OVERLAY` 贴底停靠、`KeyboardMode.NONE` 不抢焦点 + `ctypes` 直调 `libpinyin.so.15` 50 MiB 智能整句词库 + `wtype` Wayland 全应用上屏），桌面「中文键盘」图标一键唤起/收起，仅额外依赖 `gir1.2-gtklayershell-0.1`（354 KiB）。 |
| | **四方向自动旋转 & 方向锁定** | ✅ | [rmx-sensor-proxy](sdboot/debian_src/sbin/rmx-sensor-proxy) 桥接 MTK `/dev/hf_manager`（`lsm6dsm`）至 `net.hadess.SensorProxy`；实测正竖/左横/右横/倒竖、横屏触控自动映射、下拉快捷栏锁定（锁定时自动停采硬件省电）全部正常。 |
| | **硬件背光调节 + 自动亮度** | ✅ | 内核 `leds_mtk_disp.std_bl=1` 标准 `/sys/class/backlight/lcd-backlight`（0–4095）+ [rmx-brightness-daemon](sdboot/debian_src/sbin/rmx-brightness-daemon)（gamma 1.8、防滑黑保底、持久化）；联动「设置 → 电源 → 自动亮度」与环境光传感器平滑调光（支持手动偏置 + DPMS 息屏保护）。 |
| | **硬件息屏 / 亮屏 (DSI DPMS)** | ✅ | 内核 `#12` `rmx_linux_dpms=1` + `backlight.c` 判空修复；电源键短按真正关闭 DSI/背光，唤醒后自动恢复背光与触控，无 panic。 |
| | **多点触控屏 (Novatek NT36672C)** | ✅ | `/dev/input/event2` + [fix-touch-abs](sdboot/debian_src/sbin/fix-touch-abs) + [61-rmx2111-touch.rules](sdboot/debian_src/etc/udev/rules.d/61-rmx2111-touch.rules)；单点/多点触控、旋转坐标对齐、息屏唤醒恢复均正常。 |
| | **实体按键（电源/音量）** | ✅ | `/dev/input/event1`（`mtk-kpd`）；电源键短按亮息屏、长按 ≥1s 经 [rmx-session-daemon](sdboot/debian_src/sbin/rmx-session-daemon) 弹出 Phosh 原生关机/重启对话框（`elogind` + `polkitd`）；音量键原生调节 PipeWire 音量。 |
| | **GPU 3D 硬件加速 (Mali-G57 MC3)** | ✅ | `/dev/mali0`（`mali valhall r32p1-01eac0`，JM ABI `11.31`）在线；开源 `malisx2` 0.7.0 提供 Vulkan 1.3（`1.3.368`）。**Phase 2 已完成**（2026-12-13，内核 `#13`，详见 [gpu/README.md](gpu/README.md)）：补丁 `#10`（`d9c2c9222`）用 cmdline `rmx_drm_render=1` 按需开启 `DRIVER_RENDER`，`/dev/dri/renderD128` 已出现且 `rmx` 可读写；`phoc` 以 `WLR_RENDERER=gles2` 点亮并暴露 **`zwp_linux_dmabuf_v1`**(v4)；`glmark2-es2-wayland` 完整 27 场景（`GL_RENDERER=zink Vulkan 1.3(Mali-G57)`，1080×2400 上屏），实测 Score 214–485。**fd 泄漏已修复**：根因是 Mesa 25.0.7 zink 在 `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` 返回 `ENOTTY` 的错误分支漏 `close(fd)`（MTK 4.14 内核未实现该 ioctl），用户态 `gpu/zink_sync_shim/librmx_dmabuf_sync.so` 填掉该 ioctl；`phoc` fd 从修复前 `53→1020` 变为 `50→55→57` 且不随帧数增长，`vkcube-wayland` 连跑 5 次 `Too many open files`=0。设置页 Graphics 已能显示 `zink Vulkan 1.3(Mali-G57 ...)`（`rmx-session-daemon` 补 `org.gnome.SessionManager.Renderer`）。**点开「设置」必崩的最后一个 bug 也已修复**：根因是 `phoc` 缩略图渲染目标写死 `DRM_FORMAT_MOD_INVALID`，补丁 `gpu/patches/0003-phoc-linear-modifier-thumbnail.patch` 改用 LINEAR 并检查缓冲绑定（详见 [gpu/README.md](gpu/README.md) §6.10）。**默认桌面已切为 `gles2`**：真实 Phosh 下连开关「设置 → 关于」5 次 `phoc` 同一 PID、`DRI3=0`、`assert=0`，实机动画流畅；`start-phosh` 另带**运行期**守护（任何时刻异常退出 → 存 `/tmp/phoc-gles2-crash.log` → 自动切回 `pixman` 亮屏，实测 5 s），`pixman` 仍可一键回退。|
| | **硬件视频编解码 (V4L2 VCU) & `mpv` 日常集成** | ✅ | **零内核补丁打通并完成 `mpv` 硬件渲染集成**（2026-12-20，详见 [vcodec/README.md](vcodec/README.md)）：隔离 32 位 Bionic `vpud`（`/opt/rmx-vcu` + [rmx-vpud](sdboot/debian_src/sbin/rmx-vpud) + `librmx_vpud_props.so` 关 UFO）+ `librmx_v4l2_ion.so`（MMAP↔ION DMABUF、MM21 16×32 解块、`H265`↔`HEVC` 映射，**并修复 FFmpeg 5.1 `v4l2_context.c` 未初始化 CAPTURE 队列 `POLLERR` 空指针崩溃**）。`ffmpeg` 实测 1080p H.264 4.50×（CPU -64%）/ HEVC 5.34×（CPU -83%）硬解、720p H.264 3.53× / HEVC 5.83× 硬编；新增 [rmx-mpv](sdboot/debian_src/usr/local/bin/rmx-mpv) + [mpv.desktop](sdboot/debian_src/usr/share/applications/mpv.desktop)（`h264_v4l2m2m,hevc_v4l2m2m,` 自动软解兜底 + **原生 Mali-G57 Vulkan `--vo=gpu --gpu-context=waylandvk`**），1080p HEVC 播放从软解+`wlshm` 的 24.9 fps / 11.93s CPU 跃升至 **35.6 fps / 2.31s CPU（CPU 降 81%）**，H.264 降至 **2.21s CPU（降 70%）**。 |
| | **ARM64 KVM 硬件虚拟化 (`/dev/kvm`)** | ✅ | 内核 EL2 KVM 已就绪（`KVM_API_VERSION=12`、支持 8 vCPU），普通用户 `rmx` 加入 `kvm` 组即可免 root 运行；[test-kvm.py](sdboot/tools/test-kvm.py) 实机以 `uid=1000` 在 EL2 客户机执行原生 AArch64 机器码并经 `KVM_EXIT_MMIO` 写回校验通过。 |
| **电源与电池** | **电量 / 电压 / 电流 / 充电状态** | ✅ | 内核 `oplus_charger.std_psy=1` 标准 Linux µV/µA/µAh ABI，`upower` 与 Phosh 顶栏准确显示电量、充放电状态（PD 3.0 15W 正常）。 |
| | **低电量保护 / 安全关机重启** | ✅ | [rmx-lowbatt-guard](sdboot/debian_src/sbin/rmx-lowbatt-guard)（未充电 ≤3% 连续 30s 自动 `sync && poweroff` 防损 SD 卡 ext4）+ `elogind` (`CanPowerOff=yes`, `CanReboot=yes`)。 |
| | **深度休眠 (`mem` / MTK SPM)** | ✅ | **零内核补丁实机验收通过**（2026-12-20）：MT6853 经 `s2idle` + MTK LPM/SPM 实现真硬件休眠（`freezer`/`devices`/`platform` 全部 0 报错、`rtcwake` 与 `loginctl suspend` 均实测进入 `[SPM] Suspended`）；支持 **RTC (`mt6359-rtc`) 与实体电源键 (`pwrkey` IRQ 319/320) 双路唤醒**，SD 卡（`msdc1`）、Wi-Fi（NetworkManager 自动停启）、桌面与 `vpud` 均正常恢复。[50-rmx-sleep](sdboot/debian_src/lib/elogind/system-sleep/50-rmx-sleep) 在挂起前先经 Phosh DPMS 熄屏并 `sync`，已消除解锁下半屏闪烁与 DRM `pending event` 报错；[rmx-usb-mode](sdboot/debian_src/sbin/rmx-usb-mode) 在 OTG Host 模式下自动持有 `elogind` `block` 级防休眠锁。**3 分钟拔线实测待机功耗 ~60 mA（~1.2%/h，~83 小时待机）**，较仅息屏浅待机（~147 mA）降低 2.5×、较亮屏空闲（~372 mA）降低 6.2×（注：未使用的 LK 上电 `MD1` 基带占用 `26M_off_pct`，保持零内核改动收尾）。 |
| **无线与连接** | **Wi-Fi (2.4G / 5G 80MHz)** | ✅ | `wmt-init` + 16 个 CONSYS 固件 + 内置 `gen4m` + `NetworkManager` + `wpa_supplicant`；5 GHz 80 MHz 链路协商速率 390 Mbps（非 iperf 吞吐）、IPv4/IPv6 双栈、开机自启、图形配网、脱离 USB 无线 SSH。 |
| | **蓝牙 5.2 (BR/EDR + BLE + A2DP)** | ✅ | [rmx-bt-bridge](sdboot/debian_src/sbin/rmx-bt-bridge)（`/dev/stpbt` ↔ `/dev/vhci`）+ BlueZ 5.66（[main.conf](sdboot/debian_src/etc/bluetooth/main.conf)）+ [rmx-rfkill-daemon](sdboot/debian_src/sbin/rmx-rfkill-daemon)；Phosh/设置开关、扫描配对与蓝牙音箱 A2DP 播放均实测通过。 |
| | **USB RNDIS 网卡 / CDC-ACM 串口** | ✅ | 开机自动拉起 USB RNDIS（`192.168.42.2`）与 SSHD、`/dev/ttyGS0` 串口；Wi-Fi 路由优先级（metric 600）高于 RNDIS（metric 1000），共存不冲突。 |
| | **飞行模式开关** | 🟡 | [rmx-rfkill-daemon](sdboot/debian_src/sbin/rmx-rfkill-daemon) 已联动 Wi-Fi 与蓝牙开关；未接入蜂窝基带。 |
| | **4G/5G 蜂窝网络 / 通话 / 短信** | ⬜ | MTK 5G Modem（`ccci`/`md1`）依赖闭源 Android RIL/NVRAM，未接入 `ModemManager`。 |
| | **USB OTG 主机模式** | ✅ | **零内核补丁实机验收通过**（2026-12-20）：`init` 自动挂载 `configfs`，[rmx-usb-mode](sdboot/debian_src/sbin/rmx-usb-mode) + Phosh [rmx-usb-mode-gui](sdboot/debian_src/usr/local/bin/rmx-usb-mode-gui) 支持 Gadget ↔ OTG Host (5V Boost + xHCI) ↔ 仅充电切换、60s 自动回退、10% 电量护栏及 OTG Host `elogind` 防休眠锁；实机确认 USB 声卡（`snd_usb_audio` + PipeWire）即插即用。 |
| **音频** | **外放扬声器 (AW87339 PA)** | ✅ | ALSA UCM2（[mt6853-mt6359](sdboot/debian_src/usr/share/alsa/ucm2/conf.d/mt6853-mt6359/HiFi.conf)）+ PipeWire + WirePlumber + `pipewire-pulse` + `libcanberra-pulse` + `mpv`（`ao=pulse,pipewire,alsa`）；系统提示音、设置扬声器测试、本地 FLAC/MP3 播放与蓝牙热切换均正常。 |
| | **内置麦克风录音** | ✅ | UCM2 `[In] Mic`（`hw:0,10` `UL1`）经 PipeWire 实测录音正常。 |
| | **3.5mm 耳机孔 & 自动插拔切换** | ✅ | [rmx-jack-daemon](sdboot/debian_src/sbin/rmx-jack-daemon) 监听 `ACCDET` 3/4 段耳机（`SW_HEADPHONE_INSERT` / `SW_MICROPHONE_INSERT` / `SW_LINEOUT_INSERT`），插拔自动切换 PipeWire `Headphones` ↔ `Speaker` 路由。 |
| **外设与传感器** | **线性马达震动 (Haptics)** | ✅ | [rmx-haptics-bridge](sdboot/debian_src/sbin/rmx-haptics-bridge) 经 `/dev/uinput` 虚拟 `FF_RUMBLE` + [91-rmx-vibrator.rules](sdboot/debian_src/etc/udev/rules.d/91-rmx-vibrator.rules) 对接 `feedbackd`，实机验证震动正常。 |
| | **后置闪光灯 / 手电筒** | ✅ | [rmx-torch](sdboot/debian_src/sbin/rmx-torch) 驱动 MT6360 `/dev/flashlight` 并驻留持有 fd + [92-rmx-flashlight.rules](sdboot/debian_src/etc/udev/rules.d/92-rmx-flashlight.rules) + [rmx-torch.desktop](sdboot/debian_src/usr/share/applications/rmx-torch.desktop)，桌面 **Torch** 图标常亮/关闭稳定切换。 |
| | **加速度计 (`lsm6dsm`)** | ✅ | 经 `/dev/hf_manager`（`type=1`）接入 `net.hadess.SensorProxy`，支撑 Phosh 自动旋转与指南针倾斜补偿。 |
| | **环境光传感器 (`stk33502`)** | ✅ | 经 `/dev/hf_manager`（`type=5`）接入 `net.hadess.SensorProxy`（lux），已联动 `rmx-brightness-daemon` 自动亮度。 |
| | **磁力计 / 指南针 (`mmc5603`)** | ✅ | 经 `/dev/hf_manager`（`type=2`）接入 `net.hadess.SensorProxy.Compass`（`/net/hadess/SensorProxy/Compass`），支持倾斜补偿 0°–360° 航向角，按需启停。 |
| | **距离传感器 (`stk33502`)** | ✅ | 经 `/dev/hf_manager`（`type=8`）接入 `net.hadess.SensorProxy`（`HasProximity` / `ProximityNear`），按需启停。 |
| | **陀螺仪 (`lsm6dsm`)** | 🟡 | `/dev/hf_manager`（`type=4`）底层在线可读（`rmx-sensor-proxy --probe` 可直接读取 rad/s）；Linux 标准桌面暂无统一消费者接口。 |
| | **摄像头（前后置）** | ⬜ | MTK 私有 ISP 6.0 闭源管线（`/dev/kd_camera_hw` + `/dev/seninf` + `/dev/camera-isp/dip` + `/dev/ccu`），无标准 V4L2 摄像头节点；适配需 Halium/HAL3 容器桥接（约 2–3 周）。 |
| | **侧边指纹识别** | ⬜ | 闭源 TEE/TA 驱动，Linux 下无开源协议栈。 |
| | **GPS / 北斗多星座 GNSS 定位** | ✅ | **零内核补丁打通**（2026-12-20，详见 [gnss/README.md](gnss/README.md)）：隔离 64 位 Bionic `mnld`（`/opt/rmx-gnss`，仅 7.15 MiB + `librmx_mnld_props.so`）驱动 `/dev/stpgps` + `/dev/gps_emi`，经 [rmx-gnss](sdboot/debian_src/usr/local/bin/rmx-gnss) 桥接为标准 NMEA 0183 虚拟串口 `/dev/rmx-gnss`；实机稳定输出 GPS / 北斗 / GLONASS / Galileo / QZSS 全星座 NMEA 句流（`$GNGGA`/`$GNGSA`/`$GNRMC`/`$GNVTG`），停止后零残留、零待机功耗。 |
| | **硬件 FM 调频收音机 (`/dev/fm`)** | ✅ | **零内核补丁打通**（2026-12-20）：提取 3 个微型 MT6631 FM 固件（~2.5 KiB）至 `/lib/firmware/`，[rmx-fm](sdboot/debian_src/usr/local/bin/rmx-fm) 直调 `/dev/fm` ioctl（识别芯片 `0x6631`、`RDS_SUPPORT=1`、`POWERUP OK`），支持 `info`/`scan`/`seek`/`tune <MHz> --play`（经 `CONNSYS_I2S → ALSA hw:0,11 → PipeWire` 实时播放，退出自动复原混音通路并断电；插 3.5mm 有线耳机作天线）。 |
| | **NFC** | ⬜ | 国行版 realme V5（RMX2111）无 NFC 芯片（无 `/dev/st21nfc` 设备节点）。 |

---

## 二、用户态守护进程与服务清单（Debian 12 Phosh）

| 组件 | 运行阶段 / 用户 | 职责 |
|---|---|---|
| [init](sdboot/debian_src/init) | PID 1 / `root` | 挂载文件系统、配置 USB RNDIS/ACM、拉起 udev/dbus/NM/bluetoothd/elogind/upowerd/sshd 与核心硬件桥接守护进程 |
| `wmt-init` + `wifi-up` | `/init` / `root` | 初始化 MT6853 CONSYS/WMT 与 `gen4m` Wi-Fi 射频并交由 NetworkManager 接管 |
| [rmx-bt-bridge](sdboot/debian_src/sbin/rmx-bt-bridge) | `/init` / `root` | 桥接 `/dev/stpbt` ↔ `/dev/vhci`，将 MTK 蓝牙芯片注册为标准 BlueZ HCI 控制器 |
| [rmx-haptics-bridge](sdboot/debian_src/sbin/rmx-haptics-bridge) | `/init` / `root` | 经 `/dev/uinput` 将 `/sys/class/leds/vibrator` 桥接为 `FF_RUMBLE` 力反馈设备供 `feedbackd` 使用 |
| [rmx-sensor-proxy](sdboot/debian_src/sbin/rmx-sensor-proxy) | `/init` + `start-phosh` / `root` | 在 System D-Bus 提供 `net.hadess.SensorProxy` 与 `net.hadess.SensorProxy.Compass`，按需驱动 `/dev/hf_manager` |
| [rmx-lowbatt-guard](sdboot/debian_src/sbin/rmx-lowbatt-guard) | `/init` / `root` | 低电量（≤3% 放电 30s）安全关机保护 |
| [start-phosh](sdboot/debian_src/sbin/start-phosh) | `/init` / `root` → `rmx` | 拉起 `seatd`、`phoc`、`Phosh`、`squeekboard`、PipeWire/WirePlumber 与全部会话级守护进程 |
| [rmx-brightness-daemon](sdboot/debian_src/sbin/rmx-brightness-daemon) | Phosh 会话 / `rmx` | 提供 `org.gnome.SettingsDaemon.Power.Screen`（手动亮度滑块 + 环境光自动亮度调节） |
| [rmx-session-daemon](sdboot/debian_src/sbin/rmx-session-daemon) | Phosh 会话 / `rmx` | 提供 `org.gnome.SessionManager`（含 `Renderer` GPU 型号属性）、电源键长按关机菜单与 `elogind` 关机/重启/会话重启桥接 |
| [rmx-localed](sdboot/debian_src/sbin/rmx-localed) + [rmx-locale-env](sdboot/debian_src/sbin/rmx-locale-env) | System D-Bus / `start-phosh` | 提供最小 `org.freedesktop.locale1` 与动态 `LANG`/`LANGUAGE` 解析（支持设置页中英双向切换并持久化） |
| [rmx-rfkill-daemon](sdboot/debian_src/sbin/rmx-rfkill-daemon) | Phosh 会话 / `rmx` | 提供 `org.gnome.SettingsDaemon.Rfkill`，联动 BlueZ 与 NetworkManager 蓝牙/飞行模式开关 |
| [rmx-jack-daemon](sdboot/debian_src/sbin/rmx-jack-daemon) | Phosh 会话 / `rmx` | 监听 `ACCDET` 3/4 段耳机插拔事件并自动切换 PipeWire 音频输出路由 |
| [rmx-torch](sdboot/debian_src/sbin/rmx-torch) | 按需 / `rmx` | 控制 `/dev/flashlight` 手电筒常亮/关闭（驻留持有 fd 防止内核 `release` 自动熄灭） |
| [rmx-cpuinfo-bind](sdboot/debian_src/sbin/rmx-cpuinfo-bind) | `/init` / `root` | 绑定挂载增强版 `/proc/cpuinfo`（补充 `MediaTek Dimensity 720 (MT6853)`），修复设置页处理器显示 |
| [rmx-vpud](sdboot/debian_src/sbin/rmx-vpud) | `/init` / `root` | 启动隔离 32 位 Bionic `vpud` 守护进程（注入 `librmx_vpud_props.so`），为 V4L2 M2M 硬解编提供 VCU 服务 |
| [rmx-usb-mode](sdboot/debian_src/sbin/rmx-usb-mode) + [rmx-usb-mode-gui](sdboot/debian_src/usr/local/bin/rmx-usb-mode-gui) | 按需 / `root` (sudo) | USB Gadget ↔ OTG Host ↔ 仅充电切换、60s 自动回退保护与 OTG Host `elogind` 防休眠锁 |
| [50-rmx-sleep](sdboot/debian_src/lib/elogind/system-sleep/50-rmx-sleep) | `elogind` 挂起前后 / `root` | 挂起前经 Phosh DPMS 熄屏释放 CRTC0 并 `sync`（消除解锁闪烁与 DRM `pending event` 报错），记录 `/var/log/rmx-sleep.log` |
| [rmx-refresh-rate](sdboot/debian_src/usr/local/bin/rmx-refresh-rate) + [rmx-refresh-rate-gui](sdboot/debian_src/usr/local/bin/rmx-refresh-rate-gui) | 按需 + `start-phosh` / `rmx` | 60 Hz / 90 Hz 屏幕刷新率切换（`wlr-randr` + `/etc/rmx-refresh-rate` 开机自动恢复） |
| [rmx-gnss](sdboot/debian_src/usr/local/bin/rmx-gnss) | 按需 / `root` | 启停隔离 64 位 `mnld`（`/opt/rmx-gnss`）并桥接 `/dev/rmx-gnss` 标准 NMEA 0183 虚拟串口 |
| [rmx-fm](sdboot/debian_src/usr/local/bin/rmx-fm) | 按需 / `root` | MT6631 `/dev/fm` 硬件收音机调频/搜台工具，支持 `CONNSYS_I2S → PipeWire` 实时播放 |
| [rmx-zh-osk](sdboot/debian_src/usr/local/bin/rmx-zh-osk) | 按需 / `rmx` | `GtkLayerShell` + `libpinyin.so.15` + `wtype` 纯触屏中文智能拼音软键盘（桌面「中文键盘」图标） |
| [rmx-mpv](sdboot/debian_src/usr/local/bin/rmx-mpv) | 按需 / `rmx` | 自动预载 `librmx_v4l2_ion.so` + 原生 Mali-G57 Vulkan GPU VO（`waylandvk`）的硬解播放器封装（H.264/HEVC 硬解 + 自动软解回退） |

---

## 三、下一阶段规划（GPU 3D 硬件加速 + 进阶项）

### 优先级 1：GPU 3D 硬件加速（Mali-G57 MC3 · `mali valhall r32p1`）— 实机进度

本机内核驱动 `/dev/mali0`（`r32p1-01eac0`，Job Manager `MALI_USE_CSF=0`，JM ABI `11.31`）与 `/dev/dri/card0`（`mtk_drm`）均已在线，运行 **Debian 12 `glibc` aarch64**。Phase 0 实测记录见宿主工作区 `agent-session/lody/agy/sdboot-0008.md`（不在本仓库内）；**Phase 1 的源码、脚本、实测数据与截图已入库到 [gpu/](gpu/README.md)**。

**Phase 0（底层可行性验证）：✅ 已实机通过**
- `/dev/mali0` `KBASE_IOCTL_VERSION_CHECK` 返回 **`11.31`**，`kctx` 创建正常，`GET_GPUPROPS` 识别 `0x9093 r0p0`（Mali-G57 MC3 三核），全程 `dmesg` 零报错；
- `/dev/dri/card0`（`mtk_drm`）的 `CREATE_DUMB → PRIME_HANDLE_TO_FD → PRIME_FD_TO_HANDLE` 闭环往返成功（验证了 `mtk_drm_gem.c` 非 ION dma-buf 回退补丁）；
- **闭源全志 `libmali`（`libmali.so.0.32.0`，Allwinner A523）已证伪**：硬编码校验 `0x9001 r0p1` 拒绝本机 `0x9093 r0p0`，且依赖 Linux 5.6+ `/dev/dma_heap`，与 MTK 4.14 私有 72 字节 `base_jd_atom`（带 `frame_nr`）不兼容；
- **开源 `bmdhacks/malisx2` v0.7.0 直连 `/dev/mali0` 跑通 Vulkan 1.3**（`1.3.368` + 89 扩展，含 `VK_EXT_external_memory_dma_buf` / `VK_EXT_image_drm_format_modifier` / `VK_KHR_dynamic_rendering`）：`vkCmdFillBuffer` GPU 任务 `vkQueueSubmit=0`、`vkQueueWaitIdle=0`，硬件写回校验 **`0xCAFEBABE` 命中**，`dmesg` 零警告。

**Phase 1（实机部署 + 编译 + 屏幕 3D 验收）：🟡 部分通过（2026-12-13）**

完整步骤、命令与原始日志见 **[gpu/README.md](gpu/README.md)**；源码、补丁与构建脚本已入库到 `gpu/`。

*已通过：*
- **节点权限**：新增 [70-rmx-gpu.rules](gpu/config/udev/70-rmx-gpu.rules)，`/dev/mali0` 与 `/dev/ion` 由 `0600 root:root` 改为 `0660 root:video`，`rmx` 用户实测可读写；
- **驱动加载**：`malisx2` 0.7.0 识别 `deviceName=Mali-G57`、`driverInfo=v1.r44p1-malisx2.0.7.0.s564adafc16b0`、`apiVersion=1.3.368`，内核探测日志确认 72 字节 atom / JM UK `11.31` 被接受；
- **兼容层**：`libVkLayer_rmx_zink.so`（71 592 B，`GLIBC_2.17`）作为隐式层正常加载，`vulkaninfo` 列出 `VK_LAYER_RMX_zink_compat`；
- **ION 零拷贝**：`vkAllocateMemory(EXPORT, DMA_BUF)` → 层内 `ION_IOC_ALLOC`+`ION_IOC_SHARE` → `vkGetMemoryFdKHR` 返回 fd（`/proc/self/fd/N -> /dmabuf:`）→ 该 fd 再 import 成第二块 `VkDeviceMemory`，`memset` 写入经导入内存可读回（`5a 5a 5a 5a`），**别名成立**；`MULTIMEDIA(1<<10)` 与 `SYSTEM(1<<0)` 两个 heap 均验证通过；
- **WSI 层编译安装**：`vulkan-wsi-layer` + MTK ION 补丁在手机上用 `cmake -G Ninja` **原生编译成功**（gcc 12.2，`-DCMAKE_C_FLAGS=-Wno-error=maybe-uninitialized`，Vulkan 头文件需 1.4.357），产物 `libVkLayer_window_system_integration.so`（355 640 B）装入 `/usr/local/lib/`；
- **扩展暴露**：`vulkaninfo` 确认出现 **`VK_KHR_wayland_surface` rev 6** 与 **`VK_KHR_swapchain` rev 70**（含 `swapchain_maintenance1` / `swapchain_mutable_format`）；
- **Zink 3D 上屏（Mesa 22.3.6 基线）**：真机 `GL_VENDOR=Collabora Ltd`、`GL_RENDERER=zink (Mali-G57)`、`GL_VERSION=OpenGL ES 2.0 Mesa 22.3.6`；带光照旋转立方体经 `wl_shm` 提交到运行中的 Phosh，1080×2400 实测 **64–83 FPS**（`wl_shm` 双拷贝开销已含），`GL_ERROR=0`，截图 `gpu/test/screenshot-phase1-zink3d.png`；
- **Mesa 升级（本轮新增）**：`bookworm-backports` 官方 **25.0.7**（`25.0.7-2~bpo12+1`）替换 22.3.6，`libc6` 保持 `2.36-9+deb12u14` 未动，`libdrm2` 2.4.114→2.4.123（16 包升级、0 删除）；升级后 `GL_VERSION=OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1`、`GL_RENDERER=zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))`；**Wayland EGL window surface 的 `eglMakeCurrent` 空指针 SIGSEGV 已消除**（`eglMakeCurrent`/`eglSwapBuffers` 均 `GL_ERROR=0`），`glmark2-es2-wayland` 从 **exit 139 → exit 0**（1080×2184 windowed，Score 16–22）；`gpu_3d_onscreen` 1080×2400 为 21–26 FPS（**同步 `glReadPixels` 回读变慢所致，纯渲染 174–176 FPS 反而快于 22.3.6 的 153–248**）；`rmx_zink_layer` 无需改动。完整数据见 [gpu/mesa/README.md](gpu/mesa/README.md)；
- **稳定性**：全程 `dmesg` 无 `import ion handle failed`、无 `GPU fault`/`Page fault`、无 `kbase` 报错、无 `panic`/`Oops`；`phoc` 未重启，桌面全程可用。

**Phase 2（内核 `#13` + `DRIVER_RENDER` + `phoc` gles2）：✅ 通过，fd 泄漏已修复（2026-12-13）**

*已通过：*
- **内核 `#13`**：补丁 `#10`（commit `d9c2c9222`）新增 `core_param(rmx_drm_render)`，仅在 cmdline `rmx_drm_render=1` 时于 `drm_dev_alloc()` 前执行 `driver_features |= DRIVER_RENDER`；不带参数时与原厂/`#12` 逐位一致。`uname -a` 显示 `#13`，`/proc/cmdline` 含 `rmx_drm_render=1`；
- **`/dev/dri/renderD128`**：`crw-rw---- root video 226,128`，`rmx` 用户可读写（`70-rmx-gpu.rules` 已覆盖 `card*`/`renderD*`/`controlD*`）；
- **`phoc` `WLR_RENDERER=gles2`**：能点亮桌面（前提是 `WLR_DRM_NO_MODIFIERS=1`，因为 malisx2 只支持 `DRM_FORMAT_MOD_LINEAR` 且 zink 不给 `ARM_PROPRIETARY` 做 INVALID↔LINEAR 互换）；`zwp_linux_dmabuf_v1`(v4) 已出现在全局列表；
- **`glmark2-es2-wayland`**：完整 27 场景跑通（1080×2400 上屏），**Score 485**；`GL_RENDERER=zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))`、`GL_VERSION=OpenGL ES 2.0 Mesa 25.0.7-2~bpo12+1`；代表性 FPS：shading=phong 518、bump=height 635、conditionals 0/0 775、jellyfish 133、terrain 35；
- **安全兜底（启动 + 运行期）**：`start-phosh` 读 `/etc/rmx-gpu-renderer`（`pixman`/`gles2`）。启动失败或 2.5 s 内早退时保存 `/tmp/phoc-gles2-failure.log`、回写 `pixman` 并重新拉起桌面；**桌面起来后还会拉起 `__guard` 看门狗**，在运行期任何时刻 `phoc` 异常退出（SIGABRT/SIGSEGV）时保存 `/tmp/phoc-gles2-crash.log`、回写 `pixman` 并立刻以 `pixman` 重新拉起（实测 `kill -ABRT` 后 5 s 恢复）。`phoc` 用 `setsid` 启动，普通 ssh/串口断开不会误杀；
- **`dmesg`**：`GPU fault`=0、`gpu fault`=0、真实 `panic`/`Oops`=0（命中项均为 `mrdump_panic_init` / `init_oops_id` 等函数名）；`ion.*fail` 仅启动期一次 `ion_init fd register notifer fail`（debugfs 注册提示，非分配失败）。

*本轮修复（fd 泄漏）与遗留项：*
- **`phoc` fd 泄漏 —— 根因已定位并修复**：不是 `malisx2` 驱动，而是 **Mesa 25.0.7 zink 的 `zink_screen_export_dmabuf_semaphore()` 在 `drmIoctl(DMA_BUF_IOCTL_EXPORT_SYNC_FILE)` 失败分支漏了 `close(fd)`**；MTK 4.14 内核未实现该 ioctl（`ENOTTY`），所以每帧漏一个 dma-buf fd。用户态 shim `gpu/zink_sync_shim/librmx_dmabuf_sync.so` 把该 ioctl 伪装成「无 sync file 的成功返回」，让 Mesa 走成功路径自行 `close(fd)`。实测 `phoc` fd：启动 `50` → `glmark2` 完整 27 场景后 `55` → `vkcube` ×2 后 `57` → 空闲 `57`，不再增长；`shim hits=61614`、`phoc MESA: error=0`、`phoc-wlroots-CRITICAL=0`；
- **`vkcube-wayland` —— 已通过**：surface/format 由 WSI 层补丁 `0002` 修通；fd 修复后连跑 5 次（10s×2 + 4s×3）`Too many open files`=0，屏幕可见立方体，截图 `gpu/test/phase2/p2_vkcube_gles2.png`；
- **设置 → 关于 → Graphics —— 已能正确显示**：`rmx-session-daemon` 新增 `org.gnome.SessionManager.Renderer` 属性（用会话环境跑 `gnome-control-center-print-renderer` 并缓存），面板不再落到 llvmpipe 兜底；实测返回 `zink Vulkan 1.3(Mali-G57 (ARM_PROPRIETARY))`，截图 `gpu/test/phase2/p2_settings_graphics.png`（对照 `p2_settings_graphics_software.png`）；
- **~~遗留（非 fd 泄漏）~~ —— 已修复（`phoc` 缩略图 LINEAR 补丁）**：原先 `gles2` 会话里点开「设置」必现 `display server doesn't support DRI3 modifiers` → `eglCreateImageKHR failed` → `wlr_renderer_clear` 断言黑屏。根因不在 Phosh/GTK，也不在 fd 泄漏，而是 **`phoc` 的缩略图渲染目标写死 `DRM_FORMAT_MOD_INVALID`**（`phoc/src/render.c:575`），malisx2 只能做 LINEAR 且 zink 的 INVALID→LINEAR 白名单不含 `ARM_PROPRIETARY`（`zink_resource.c:2022`），于是 `eglCreateImageKHR` 失败、`wlr_renderer_begin_with_buffer()` 的失败又被忽略，`wlr_renderer_clear` 命中 `assert(r->rendering)`（`wlr_renderer.c:105`）而 `abort`。补丁 `gpu/patches/0003-phoc-linear-modifier-thumbnail.patch` 改用 `DRM_FORMAT_MOD_LINEAR` 并检查绑定返回值。实测真实 Phosh + `phoc gles2` 下连续开关「设置 → 关于」5 次 `phoc` 同一 PID、`DRI3=0`、`assert=0`；详见 [gpu/README.md](gpu/README.md) §6.10。

截图：`gpu/test/phase2/p2_baseline_pixman.png`、`p2_gles2_desktop.png`、`p2_gles2_nomod.png`、`p2_vkcube_gles2.png`、**`p2_phosh_gles2_settings.png`（真实 Phosh + `phoc gles2` 会话的 About 页，Graphics = `zink Vulkan 1.3(Mali-G57 ...)`）**、`p2_settings_graphics.png`、`p2_settings_graphics_software.png`、`p2_settings_pixman.png`、`p2_final_pixman_desktop.png`。

*Phase 1 当时被阻塞（历史记录，以下各项现已全部解决/超越）：*
- **`vkcube-wayland`**：`demo_create_surface` 断言失败（`vkCreateWaylandSurfaceKHR` 返回 `-1` / `VK_ERROR_OUT_OF_HOST_MEMORY`）。用 Debug 版 WSI 层定位到 `wsi/wayland/surface.cpp:261: Failed to obtain zwp_linux_dma_buf_v1 interface.`；
- ~~**`glmark2-es2-wayland`**：SIGSEGV（窗口 surface 路径）~~ —— **本轮 Mesa 25.0.7 已修复**：窗口模式与 `--off-screen` 均正常退出（exit 0）。Mesa 22.3.6 时 `llvmpipe` 对照可跑、`--off-screen` 亦崩，定位为 zink 的 Wayland window 后端问题；
- **根因 1**：运行中的 `phoc` 用 `WLR_RENDERER=pixman`，`wayland-info` 的 39 个全局里**没有** `zwp_linux_dmabuf_v1` / `zwp_linux_surface_synchronization_v1`；
- **根因 2**：内核 `mtk_drm_driver.driver_features` **缺 `DRIVER_RENDER`**（`DRIVER_MODESET|DRIVER_GEM|DRIVER_PRIME|DRIVER_ATOMIC`），因此只有 `/dev/dri/card0`、**无 `/dev/dri/renderD128`**，wlroots GLES2 后端直接报 `Failed to find any DRM render node`；
- ~~**根因 3**：Mesa 22.3 zink 在 EGL window surface 的 `eglMakeCurrent` 处段错误（`ldr w2, [x0, #8]`，`x0=NULL`）~~ —— **已由 Mesa 25.0.7 修复**；升级前 surfaceless/pbuffer 路径即正常，说明问题局限在 22.3.6 的 Wayland window 后端；
- 按任务要求**未**本轮切换运行中的 `phoc` 到 `gles2`（且根因 2 未解前切了也起不来）。

**Phase 2 收尾状态（2026-12-13）：✅ 已完成**
- 内核 `#13` + `DRIVER_RENDER` + `renderD128`：已上线；
- `phoc WLR_RENDERER=gles2` + `WLR_DRM_NO_MODIFIERS=1`：可点亮并暴露 `zwp_linux_dmabuf_v1`；
- fd 泄漏：根因在 Mesa 25.0.7 zink（`EXPORT_SYNC_FILE` 失败分支漏 `close`），由 `gpu/zink_sync_shim/` 用户态修复，`phoc` fd 稳定；
- `glmark2-es2-wayland` 完整 27 场景、`vkcube-wayland` 连续多次：均通过；
- 设置 → 关于 → Graphics：显示 `zink Vulkan 1.3(Mali-G57 ...)`；
- **打开「设置」导致 `phoc` 崩溃 —— 已修复**（`phoc` 缩略图 LINEAR 补丁，见 [gpu/README.md](gpu/README.md) §6.10），真实 Phosh `gles2` 下连开关 5 次不再崩；
- **运行期崩溃自动回退**：`start-phosh` 在 `gles2` 桌面点亮后常驻 `__guard`，任何时刻 `phoc` 异常退出都会保存 `/tmp/phoc-gles2-crash.log` 并自动切回 `pixman` 亮屏（实测 SIGABRT 后 5 s）；
- **默认桌面：`gles2`**（已修好且带运行期守护）；`pixman` 仍可一键回退（`start-phosh pixman`）。

**Phase 3（应用生态验证）：✅ 已全部完成（2026-12-20，历史基线见 [gpu/PHASE3_REPORT.md](gpu/PHASE3_REPORT.md)）**
- **浏览器 WebGL（Firefox ESR `153.9.0esr`）**：✅ 原生 Wayland（`MOZ_ENABLE_WAYLAND=1` + `zink-env.sh`）实测 **WebGL 1.0 达 53.0 FPS**，识别硬件 Mali GPU（反指纹归类 `Mali-G51, or similar`，非 `llvmpipe`）；
- **`mpv` 视频播放**：✅ 已通过 [rmx-mpv](sdboot/debian_src/usr/local/bin/rmx-mpv) 打通 **MT6853 V4L2 M2M 硬解 + 原生 Mali-G57 Vulkan GPU 渲染（`--vo=gpu --gpu-context=waylandvk --gpu-api=vulkan`）**：1080p HEVC 实测 **35.6 fps / 2.31s CPU（较软解+`wlshm` 省 81% CPU，较软解+Vulkan 省 55% CPU）**，1080p H.264 实测 **35.7 fps / 2.21s CPU（省 70% CPU）**，且支持 VP9/AV1/MPEG4 自动软解兜底；
- **触屏中文输入法**：✅ 已自研上线 [rmx-zh-osk](sdboot/debian_src/usr/local/bin/rmx-zh-osk)（`GtkLayerShell` + `libpinyin.so.15` + `wtype`），仅需 354 KiB `gir1.2-gtklayershell-0.1`，不抢焦点、全 Wayland 应用通用上屏。

> 已淘汰路线：闭源 `libmali`（全志 A523 版证伪）与 `libhybris`（Bionic + 48 个 Android 库）均降为兜底/放弃，主路线锁定「开源 `malisx2`（Vulkan 1.3）+ Mesa Zink（GLES 3.2/GL over Vulkan）」。

### 已完成优化与远期可选进阶项
- **深度休眠（`mem` / MTK SPM）**：✅ 已零内核补丁验收通过（~60 mA / ~1.2%/h，支持电源键与 RTC 双路唤醒，见总表）。
- **开机速度优化**：✅ 已完成 `debian_src/init` 与 `start-phosh` 并行化精简（精简 `udevadm settle`、`NetworkManager` 后台并行、跳过冗余 `7× usermod` 与全目录 `chown -R`、复用已运行 `seatd`、后台写入 `gsettings`），预计削减约 12–18 s 冷启耗时。
- **摄像头 / 指纹 / 蜂窝基带（远期 / 闭源受限）**：摄像头（MTK ISP 6.0）、指纹（Goodix TEE TA）与 5G 基带（`ccci`/`md1`）强依赖闭源 Android HAL/TEE，留作未来 Halium/独立容器方向。
