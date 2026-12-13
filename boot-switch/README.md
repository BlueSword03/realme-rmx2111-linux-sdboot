# RMX2111 Boot-Switch（Android 13 ↔ Debian 12 Phosh 双系统切换）

通过校验并刷写 32 MiB `boot` 分区（`PARTNAME=boot` / `sdc52`）后安全重启，在 **Android 13（AlphaDroid + KVM + Magisk）** 与 **SD 卡 Debian 12（Phosh）** 之间一键互相切换。

---

## v1.3 变更（2026-12-13）

- **Linux 内核镜像同步为 `#13`（cmdline 含 `rmx_drm_render=1`）**：`boot_linux.img` 现由内核 `#13`（`Linux version 4.14.186 ... #13 SMP PREEMPT`，构建时间 2026-12-13 15:43）的 `boot_sdboot_vt.img` 32 MiB 零填充而成，SHA256 `83657f7461681f01a4de9f0eb4e1dda5055f12373d1c95e3646cbbaeeba8329e`。
  - 内核侧补丁 #10：`drm/mediatek` 按 cmdline 开关 `rmx_drm_render=1` 按需打开 `DRIVER_RENDER`（日志 `DRIVER_RENDER enabled via rmx_drm_render=1`），从而出现 `/dev/dri/renderD128`，使 phoc gles2（zink + Mali-G57 / malisx2）可用；不带该参数时行为与旧内核一致。
  - cmdline 仍为唯一权威常量（`sdboot/build.sh` 的 `LINUX_CMDLINE`）：`bootopt=64S3,32N2,64N2 buildvariant=user oplus_charger.std_psy=1 leds_mtk_disp.std_bl=1 rmx_linux_dpms=1 rmx_drm_render=1`。
- **同步非阻塞 `init.c`（`caa73d6`，拔线冷启修复）**：ramdisk 中的 PID 1 `init` 由已提交的 `sdboot/init.c` 重新编译得到（与 `sdboot/build/init` 逐字节一致），修复「不插 USB 数据线冷启时卡在 `USB serial fd=N, logging enabled` 之后」。
  - 根因：内核 `u_serial.c:gs_write_room()` 在主机从未对 `/dev/ttyACM0` 做 `SET_CONFIGURATION`（`port_usb == NULL`）时返回 0，而旧 init 以阻塞方式向 `/dev/ttyGS0` 写日志，`n_tty_write()` 永久睡眠导致 PID 1 卡死。
  - 修复：串口 fd 一律 `O_NONBLOCK`，写前 `poll(POLLOUT, 0)`，写不进去就丢弃；`logmsg()` 的 stdout 与串口两路都走非阻塞路径；串口交互 shell 改为后台 waiter（跨 fork 用 `MAP_SHARED` 记录接管状态）；`/dev/ttyGS0` 等待由 4s 缩短为 2s 且不出现也不阻断启动。实机拔线冷启已验收通过。
- **根文件系统（SD 上 `alpine.ext4` / 本仓库 `sdboot/out/debian.ext4`）同步最新 `debian_src/`**：`sdboot/mkdebian.sh --overlay` 改为遍历 `debian_src/sbin/`、`usr/share/locale/**/*.mo`、`usr/share/applications/*.desktop`、`usr/share/dbus-1/system-services/*.service`，新增 `rmx-localed` / `rmx-locale-env` / `rmx-session-restart*` / `rmx-sensor-proxy` / `70-rmx-gpu.rules` / `org.freedesktop.locale1.*` / `50-rmx-locale.rules` / `90-rmx-session` / `zink-env.sh` / `phosh.mo` 等不再依赖手工名单。
- **Android 侧未改动**：仍为 v1.2 的 Material Design 3 APK（`com.google.android.material:material:1.12.0`，`9.5 MiB` / `9,938,765` B，versionName `2.0-md3`，包名 `dev.rmx2111.bootswitch`），签名证书与旧版一致，可 `adb install -r` 覆盖。
- **Linux 侧 `switch-to-android-gui.py`** 保持 v1.2 的 GTK3 文字重影修复版（`0c69817`），本次未改动，重新打包进 v1.3。
- 打包脚本 `package-release.sh` 默认版本号由 `v1.2` 更新为 `v1.3`（仍支持 `bash package-release.sh <version>` 覆盖）。产物：`build/rmx2111-boot-switch-v1.3.tar.gz` + `.sha256`。

---

## v1.2 变更（2026-12-13）

- **Android App 升级为 Material Design 3**：改用官方 `com.google.android.material:material:1.12.0` 与 Gradle 构建（AGP 9.3.0 / Gradle 9.5 / JDK 25 / compileSdk 37），跟随系统深浅色、Android 12+ 壁纸动态取色（Material You），状态胶囊 / 卡片 / 胶囊按钮 / MaterialAlertDialog 全部使用 MD3 颜色角色。APK 体积由 25 KB 增至约 9.5 MiB（自带 AndroidX/Material 资源）。
- **Linux 侧修复 GTK3 文字重影**（`linux/switch-to-android-gui.py`，`0c69817`）：彩色底块改用 `inset box-shadow` 绘制，避免独立图层 + 局部重绘叠加；`set_busy()` 改用样式类而非 `set_sensitive(False)`，按钮始终留在 normal 绘制路径；显式覆盖 `:hover`/`:active`/`:focus` 并取消焦点环；修正默认按钮（“确定执行”）未成为 default 的问题；标题栏纳入统一深色样式。
- 内核镜像仍为 `#12`（`boot_linux.img` = `755fa91b...`，32 MiB 零填充并清除 AVB 页脚），双端 SHA256 校验逻辑未变。
- 打包脚本 `package-release.sh` 默认版本号由 `v1.0` 更新为 `v1.2`（仍支持 `bash package-release.sh <version>` 覆盖）。产物：`build/rmx2111-boot-switch-v1.2.tar.gz` + `.sha256`。

---

## 核心安全设计

1. **统一 32 MiB 镜像与 AVB 页脚清理**
   - `boot_android.img`（`33,554,432` B）末尾含 `AVB0`/`AVBf` 页脚；
   - `boot_linux.img` 由 `boot_sdboot_vt.img` 尾部零填充至精确 `33,554,432` B，彻底清除旧 Android 遗留页脚。
2. **动态识别 `boot` 分区**
   - 不盲写硬编码设备号：扫描 `/sys/class/block/*/uevent` 匹配唯一 `PARTNAME=boot`，并与 `by-name/boot`（Android）或 `by-partlabel/boot`（Linux）交叉核验，且验证分区大小精确为 `33554432` 字节。
3. **刷前 + 刷后回读双重 SHA256 校验**
   - 刷前验证大小、`ANDROID!` 魔数和 `SHA256SUMS`；
   - 刷前若发现 `boot` 分区已是目标镜像，自动跳过冗余 UFS 写入；
   - `dd bs=4194304 conv=fsync` 写完后，`sync` + `flushbufs` 并**全量回读 32 MiB 复核 SHA256**，任何不匹配都会中止重启并尝试自动回滚。
4. **安全重启 & 硬件兜底**
   - Android 侧走 `svc power reboot`（优雅停机）；Linux 侧先 `sync` + `sysrq-s` + `mount -o remount,ro /` 再 `busybox reboot -f`（保护 SD 卡 ext4）；
   - 全程不触碰 `recovery`（TWRP）和 `lk`，随时可用音量键进 TWRP/Fastboot 恢复。

---

## 构建与部署

### 1. 生成 32 MiB 镜像与编译 Android APK（宿主机）

```bash
cd /home/bluesword/Projects/Realme_V5/linux_port-sdboot/boot-switch
bash prepare-images.sh          # 生成 build/images/{boot_android.img,boot_linux.img,SHA256SUMS}
bash android/build-apk.sh       # Gradle 构建并签名 build/BootSwitch-rmx2111.apk
bash deploy-linux.sh --bundle   # 生成 build/linux-boot-switch-bundle.tar.gz
```

> **Android 侧构建说明（v2.0-md3 起）**
> - UI 采用官方 **Material Design 3**（`com.google.android.material:material:1.12.0`）：
>   跟随系统深浅色，Android 12+ 支持从壁纸动态取色（Material You），否则回退品牌蓝；
>   状态胶囊 / 卡片 / 胶囊按钮 / MaterialAlertDialog 全部使用 MD3 颜色角色。
> - 工程位于 [android/gradle/](android/gradle/)，AGP 9.3.0 + Gradle ≥ 9.3（实测 9.5.0）+ JDK ≥ 11 + compileSdk 37。
> - `build-apk.sh` 会自动探测 Gradle（`GRADLE_BIN` → PATH → `~/.gradle/wrapper/dists`），
>   首次构建需要联网拉取 Material / AndroidX 依赖（约 150 MB，之后走本地缓存）；
>   APK 体积由 25 KB 增至约 10 MB（自带 Android appcompat/material 资源）。
> - 仍使用 `build/bootswitch-debug.keystore` 同一证书签名，`adb install -r` 可直接覆盖旧版。

Android 端实机截图（v2.0-md3，RMX2111 / Android 13）：

| 浅色 | 深色 | 确认对话框 | 快捷磁贴 |
|---|---|---|---|
| ![light](docs/screenshots/android-md3-light.png) | ![dark](docs/screenshots/android-md3-dark.png) | ![dialog](docs/screenshots/android-md3-dialog.png) | ![tile](docs/screenshots/android-md3-qs-tile.png) |

> UI 文案只描述「Android / 备用系统镜像 / boot 分区」这类通用角色，不写死发行版名（Debian、Phosh）或
> Root 实现（Magisk）。换成 Alpine、postmarketOS、Ubuntu Touch 或别的 Root 方案时，界面无需改动；
> 具体发行版名只出现在执行日志里脚本自己的输出中。

### 2. 部署到 Android 侧（手机在 Android 系统并连上 `adb`）

```bash
bash deploy-android.sh
```

部署完成后：
- 在手机桌面打开 **「双系统切换」**，授予 Magisk Root 权限，即可看到状态并一键切到 Debian Linux；
- 下拉通知栏 → 编辑快捷磁贴 → 拖出 **「切换 Linux」** 磁贴，随时下拉一键弹窗确认切换。

### 3. 部署到 Linux 侧（手机在 Debian Phosh 并连上 USB RNDIS 或 Wi-Fi SSH）

```bash
bash deploy-linux.sh --ssh root@192.168.42.2
```

部署完成后：
- 在 Phosh 应用抽屉点击 **「切换到 Android」** 即可弹窗确认、刷入并重启回 Android 13；
- 串口或 SSH 也可以直接执行：`sudo /usr/local/sbin/boot-switch to-android`。

---

## 首次上机安全演练建议（强烈推荐）

在真正点击「刷入并重启」前，先在任意一侧测一次 **无重启回读演练**：

```bash
# Android 侧演练（写完校验后立刻写回 Android，不重启）
adb shell "su -c '/system/bin/sh /data/local/boot-switch/boot-switch.sh to-linux --no-reboot'"
adb shell "su -c '/system/bin/sh /data/local/boot-switch/boot-switch.sh to-android --no-reboot'"

# Linux 侧演练（写完校验后立刻写回 Linux，不重启）
sudo /usr/local/sbin/boot-switch to-android --no-reboot
sudo /usr/local/sbin/boot-switch to-linux --no-reboot
```

## 日后更新内核

- **更新了 Android Magisk / Boot**：在 Android App 点「备份当前 Android Boot」（或 `boot-switch.sh backup-android`），并把更新后的镜像同步给 Linux 侧 `/opt/boot-switch/`（或 SD 卡 `/boot-switch/` 后两边跑 `sync-from-sd`）。
- **更新了 Linux 内核**：在宿主机重新执行 `prepare-images.sh` 后重跑 `deploy-android.sh` / `deploy-linux.sh`。

---

## 注意事项

- **`boot-switch.sh` 的 SD rootfs 校验仍按历史文件名 `alpine.ext4` 判断**（`android/boot-switch.sh` 的 `check_sdcard()` 与 `flash_target()`）：
  - 只检查 `/mnt/media_rw/<分区>/alpine.ext4` 是否存在，找不到时会 `die "SD card is mounted but alpine.ext4 was not found!"`；
  - 当前 SD 卡上的 Debian 12 rootfs 实际沿用该文件名存放（`debian.ext4` 仅是本仓库 `sdboot/out/` 下的构建产物名），所以现行部署可正常工作；
  - 若 P0 回归时重新把镜像推成 `debian.ext4`（或改名），刷写 Linux 镜像会被该检查拦下，需 `--force` 或保持文件名为 `alpine.ext4`。
  - **本版未改动 `boot-switch.sh` 逻辑**，此处仅记录该现状供后续整理命名时一并处理。

---

## SD rootfs 文件名实机核实（2026-12-13，GPU Phase 1 期间）

在真机上直接读取 block/loop 状态，确认当前**正在运行**的 rootfs 就是该历史文件名：

```text
# losetup -a
/dev/loop0: [45825]:27 (/mnt/sd/alpine.ext4)
# cat /sys/block/loop0/loop/backing_file
/mnt/sd/alpine.ext4
```

`/dev/mmcblk0p1`（7.4 GiB vfat，即 SD 卡第 1 分区）上的 ext4 镜像清单：

```text
alpine.ext4         4 288 675 840 B   ← 当前运行中的 Debian 12 rootfs
alpine.ext4.bak       536 870 912 B
alpine-3.20.ext4.bak  536 870 912 B
boot_android.img       33 554 432 B
boot_sdboot.img        23 144 448 B
```

结论：

- **没有** `rootfs.ext4`、也**没有** `debian.ext4` 落在 SD 卡上；
  `sdboot/init.c` 里的 `IMG_PATH = SDMNT "/rootfs.ext4"` 是**早期 Alpine 遗留的兜底路径**，
  当前启动链走的是 `ALPINE_PATH = SDMNT "/alpine.ext4"`（`init.c` 中 Alpine 分支优先尝试）。
- `sdboot/mkdebian.sh` 产出的本地文件名是 `sdboot/out/debian.ext4`，
  **部署到 SD 卡时必须改名为 `alpine.ext4`**，否则 `init.c` 不会挂载它、`boot-switch.sh`
  的 SD 校验也会 `die "SD card is mounted but alpine.ext4 was not found!"`。
- 因此 `boot-switch.sh` 里写死 `alpine.ext4` **不是当前故障点**（该文件确实存在），
  但它和 `mkdebian.sh` 的产物名 `debian.ext4` 之间的不一致是**实打实的命名隐患**：
  只要按 `mkdebian.sh` 的默认产物名部署，就会同时踩到启动链与切换工具两处。
  建议后续统一为「构建产物名 = SD 上文件名」，或让两处都读同一个配置项。
