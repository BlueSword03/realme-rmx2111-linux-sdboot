# RMX2111（realme V5 / MT6853）Debian 12 + Phosh 硬件功能矩阵

> **更新日期**：2026-12-10  
> **目标设备**：realme V5（RMX2111 / MT6853 天玑 720 / 8 GB RAM / 1080×2400 90Hz LCD）  
> **运行环境**：SD 卡无损双系统 · 内核 `4.14.186-by-sanba-coolapk@sanba #12`（`CONFIG_VT=y` + `KVM` + cmdline 隔离）· Debian 12 (`bookworm`, `arm64`, `glibc`) · Phosh 0.24 / `phoc` 0.24

---

## 一、整机硬件与子系统支持总表

状态图例：✅ 实机完整可用 ｜ 🟡 部分可用 / 通道已通 ｜ ⏸️ 暂搁置 ｜ ⬜ 未适配 / 受闭源限制

| 类别 | 硬件 / 子系统 | 状态 | 实现方式与实机验收结果 |
|---|---|---|---|
| **启动与存储** | **SD-Boot 无损启动** | ✅ | UFS 系统/数据分区零触碰；仅替换 `boot` 分区 ramdisk，经 `mmcblk0p1` 上 ext4 镜像 `switch_root` 启动。 |
| | **Android 13 ↔ Debian 12 双端一键切换** | ✅ | [boot-switch/README.md](boot-switch/README.md)；Android 侧 APK + 快捷磁贴、Linux 侧桌面图标双向一键切换，32 MiB 刷前/刷后全量 SHA256 校验；**双端均已同步至内核 `#12`**（`755fa91b...`）。 |
| | **Rootfs 存储空间** | ✅ | 保持 FAT32（兼容 Android 10–17 零误弹格式化），无损扩容至 **4090 MiB**（可用 ~1.8 GiB，262,144 inodes），`e2fsck` 0 错误；[mkdebian.sh](sdboot/mkdebian.sh) 默认同步为 4090 MiB。 |
| **显示与交互** | **LCD 显示输出 (1080×2400)** | ✅ | MTK DRM/KMS（`/dev/dri/card0`，含非 ION dma-buf PRIME 回退补丁）+ `phoc` 0.24 / `Phosh` 0.24（绑 A76 大核、禁动画优化）+ XWayland + `squeekboard` + GNOME Settings 43.6 + 中英 Locale。 |
| | **四方向自动旋转 & 方向锁定** | ✅ | [rmx-sensor-proxy](sdboot/debian_src/sbin/rmx-sensor-proxy) 桥接 MTK `/dev/hf_manager`（`lsm6dsm`）至 `net.hadess.SensorProxy`；实测正竖/左横/右横/倒竖、横屏触控自动映射、下拉快捷栏锁定（锁定时自动停采硬件省电）全部正常。 |
| | **硬件背光调节 + 自动亮度** | ✅ | 内核 `leds_mtk_disp.std_bl=1` 标准 `/sys/class/backlight/lcd-backlight`（0–4095）+ [rmx-brightness-daemon](sdboot/debian_src/sbin/rmx-brightness-daemon)（gamma 1.8、防滑黑保底、持久化）；联动「设置 → 电源 → 自动亮度」与环境光传感器平滑调光（支持手动偏置 + DPMS 息屏保护）。 |
| | **硬件息屏 / 亮屏 (DSI DPMS)** | ✅ | 内核 `#12` `rmx_linux_dpms=1` + `backlight.c` 判空修复；电源键短按真正关闭 DSI/背光，唤醒后自动恢复背光与触控，无 panic。 |
| | **多点触控屏 (Novatek NT36672C)** | ✅ | `/dev/input/event2` + [fix-touch-abs](sdboot/debian_src/sbin/fix-touch-abs) + [61-rmx2111-touch.rules](sdboot/debian_src/etc/udev/rules.d/61-rmx2111-touch.rules)；单点/多点触控、旋转坐标对齐、息屏唤醒恢复均正常。 |
| | **实体按键（电源/音量）** | ✅ | `/dev/input/event1`（`mtk-kpd`）；电源键短按亮息屏、长按 ≥1s 经 [rmx-session-daemon](sdboot/debian_src/sbin/rmx-session-daemon) 弹出 Phosh 原生关机/重启对话框（`elogind` + `polkitd`）；音量键原生调节 PipeWire 音量。 |
| | **GPU 3D 硬件加速 (Mali-G57 MC3)** | ⬜ | `/dev/mali0`（`mali valhall r32p1-01eac0`，JM ABI `11.31`）内核驱动已在线；当前桌面走 Pixman/Cairo 软件渲染（详见下方 **Phase 0 加速规划**）。 |
| | **硬件视频编解码 (V4L2 VCU)** | ⬜ | `/dev/video1..3` 节点存在但 VCU 固件与标准 V4L2 接口不匹配，当前 `mpv` 走软解 + `wlshm`。 |
| **电源与电池** | **电量 / 电压 / 电流 / 充电状态** | ✅ | 内核 `oplus_charger.std_psy=1` 标准 Linux µV/µA/µAh ABI，`upower` 与 Phosh 顶栏准确显示电量、充放电状态（PD 3.0 15W 正常）。 |
| | **低电量保护 / 安全关机重启** | ✅ | [rmx-lowbatt-guard](sdboot/debian_src/sbin/rmx-lowbatt-guard)（未充电 ≤3% 连续 30s 自动 `sync && poweroff` 防损 SD 卡 ext4）+ `elogind` (`CanPowerOff=yes`, `CanReboot=yes`)。 |
| | **深度休眠 (`mem` / S3)** | ⏸️ | 暂搁置；当前息屏为 DSI/背光关闭浅待机（已释放 `cmdq_pm_lock`），尚未推进整机 S3 深度挂起。 |
| **无线与连接** | **Wi-Fi (2.4G / 5G 80MHz)** | ✅ | `wmt-init` + 16 个 CONSYS 固件 + 内置 `gen4m` + `NetworkManager` + `wpa_supplicant`；实测 5 GHz 390 Mbps、IPv4/IPv6 双栈、开机自启、图形配网、脱离 USB 无线 SSH。 |
| | **蓝牙 5.2 (BR/EDR + BLE + A2DP)** | ✅ | [rmx-bt-bridge](sdboot/debian_src/sbin/rmx-bt-bridge)（`/dev/stpbt` ↔ `/dev/vhci`）+ BlueZ 5.66（[main.conf](sdboot/debian_src/etc/bluetooth/main.conf)）+ [rmx-rfkill-daemon](sdboot/debian_src/sbin/rmx-rfkill-daemon)；Phosh/设置开关、扫描配对与蓝牙音箱 A2DP 播放均实测通过。 |
| | **USB RNDIS 网卡 / CDC-ACM 串口** | ✅ | 开机自动拉起 USB RNDIS（`192.168.42.2`）与 SSHD、`/dev/ttyGS0` 串口；Wi-Fi 路由优先级（metric 600）高于 RNDIS（metric 1000），共存不冲突。 |
| | **飞行模式开关** | 🟡 | [rmx-rfkill-daemon](sdboot/debian_src/sbin/rmx-rfkill-daemon) 已联动 Wi-Fi 与蓝牙开关；未接入蜂窝基带。 |
| | **4G/5G 蜂窝网络 / 通话 / 短信** | ⬜ | MTK 5G Modem（`ccci`/`md1`）依赖闭源 Android RIL/NVRAM，未接入 `ModemManager`。 |
| | **USB OTG 主机模式** | ⬜ | 当前固定为 USB Gadget 从设备（RNDIS + ACM），未适配角色切换。 |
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
| | **GPS / 北斗 / NFC (`st21nfc`)** | ⬜ | MTK `mnld` 闭源定位服务与 NFC 尚未接入 Linux 生态。 |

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
| [rmx-session-daemon](sdboot/debian_src/sbin/rmx-session-daemon) | Phosh 会话 / `rmx` | 提供 `org.gnome.SessionManager`、电源键长按关机菜单与 `elogind` 关机/重启桥接 |
| [rmx-rfkill-daemon](sdboot/debian_src/sbin/rmx-rfkill-daemon) | Phosh 会话 / `rmx` | 提供 `org.gnome.SettingsDaemon.Rfkill`，联动 BlueZ 与 NetworkManager 蓝牙/飞行模式开关 |
| [rmx-jack-daemon](sdboot/debian_src/sbin/rmx-jack-daemon) | Phosh 会话 / `rmx` | 监听 `ACCDET` 3/4 段耳机插拔事件并自动切换 PipeWire 音频输出路由 |
| [rmx-torch](sdboot/debian_src/sbin/rmx-torch) | 按需 / `rmx` | 控制 `/dev/flashlight` 手电筒常亮/关闭（驻留持有 fd 防止内核 `release` 自动熄灭） |

---

## 三、下一阶段规划（GPU 3D 硬件加速 + 进阶项）

### 优先级 1：GPU 3D 硬件加速（Mali-G57 MC3 · `mali valhall r32p1`）

本机内核驱动 `/dev/mali0`（`r32p1-01eac0`，Job Manager `MALI_USE_CSF=0`，JM ABI `11.31`）与 `/dev/dri/card0`（`mtk_drm`）均已在线，且当前系统为 **Debian 12 `glibc` aarch64**。规划按「**先探路线 A（原生 glibc `libmali`），若无合适 blob 再走路线 B（`libhybris` + 本机原生 `libGLES_mali.so`）**」分阶段推进：

1. **Phase 0（底层可行性验证，零风险）**
   - 实机测试 `/dev/mali0` `KBASE_IOCTL_VERSION_CHECK`，验证返回 `11.31` 及 MFG 供电/时钟无挂死；
   - 验证 `/dev/dri/card0`（`mtk_drm`）的 `DRM_IOCTL_PRIME_HANDLE_TO_FD` 与 GBM 互操作性；
   - 摸排公开渠道（MediaTek Genio 700/1200 `MT8390/MT8395` BSP / ARM Linux `libmali`）是否能获取 `aarch64 glibc wayland+gbm` Mali-G57 (JM) 用户态库；同时评估本机 `.verify/vtree/lib64/egl/libGLES_mali.so` 走 `libhybris` 所需的最小依赖集。
2. **Phase 1（离屏 & Wayland 客户端硬渲染跑通）**
   - 使用 `kmscube` / `es2gears_wayland` / `glmark2-es2-wayland` 验证 OpenGL ES 3.x 硬渲染帧率、内存回收与 DPMS 息屏唤醒稳定性。
3. **Phase 2（合成器切换）**
   - 将 [start-phosh](sdboot/debian_src/sbin/start-phosh) 从 `WLR_RENDERER=pixman` 切换至 `gles2`（并保留一键回退 `pixman` 开关），验收桌面流畅度、横竖屏旋转、DPMS 亮息屏与发热功耗。
4. **Phase 3（应用生态验证）**
   - 验证浏览器 WebGL、`mpv --gpu-context=wayland` 硬件缩放与（若支持）Vulkan。

### 其他可选进阶项
- **深度休眠（Phase 3 `mem` / S3）**：测试整机挂起与 Wi-Fi/BT/触控唤醒恢复，显著提升息屏待机续航。
- **桌面日常体验**：中文输入法（`fcitx5` / `squeekboard` 中文布局）、浏览器（Firefox/Epiphany）与常用开发工具链。
- **摄像头（远期 / 低优先级）**：若未来走通 `libhybris` 基础设施，可再评估借助轻量 Android HAL3 容器 + `v4l2loopback` 桥接多摄。
