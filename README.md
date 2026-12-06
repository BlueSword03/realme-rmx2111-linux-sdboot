# linux_port-sdboot

realme V5（RMX2111 / MT6853 / 天玑720）的 **SD 卡启动 Linux** 工具链。

不修改内核、不碰 UFS、随时可回滚到 Android —— 通过替换 `boot` 分区的 ramdisk，
在 SD 卡上的 ext4 镜像里启动 Alpine Linux，带触摸图形界面。

---

## 当前状态

| 能力 | 状态 |
|---|---|
| 4.14.186 内核启动 | ✅ 复用机内 `4.14.186-by-sanba-coolapk@sanba #7`（含 KVM/容器/CONSYS），kernel/dtb 逐字节未二次修改 |
| SD 卡 ext4 rootfs（loop 挂载 + switch_root） | ✅ |
| Alpine Linux 3.20 (musl aarch64) | ✅ |
| Debian 12 (`bookworm`, `arm64`) + SSH + XFCE 4.18 桌面 | ✅ `debian` 分支已实机点亮（`Xvfb` + `x11-kms-bridge` 复用 `kms-display` `/tmp/kms-fb.sock` 脏矩形直刷 + `evdev` 触摸直通 + `onboard` 虚拟键盘 + 2x HiDPI，免疫 MTK DRM 黑屏且支持与九宫格面板无缝切换） |
| Python 3.12 | ✅ |
| USB CDC-ACM 串口终端 | ✅ |
| USB RNDIS 网络 + apk 联网 | ✅ |
| DRM/KMS 显示（1080×2400 @60/90Hz） | ✅ |
| 触摸输入（evdev） | ✅ |
| 自制图形界面 + 状态栏 | ✅ v1 |
| 背光调节 | ✅ 1..2047，DISPLAY 页可调 |
| TTF 字体 | ✅ stb_truetype + DejaVuSans |
| 电池/充电信息 | ✅ 电池页已显示真实 `VBAT`、`VBUS`（`battery/charge_now` mV）、`USB PD 3.0` 与带充放电正负号的 `Current`/`Power`（移除硬编码 `battery/current_max=2000`）；实测 PD 3.0 5V/3A（15W）满血通过（本机单电芯 VOOC30，原厂 ColorOS 亦锁定 5V/3A、OVP 5.8V） |
| 日志查看 | ✅ 日志页读尾部 4KB |
| 触摸手势 | ✅ 点击 / 水平滑动切页 / 长按 |
| WiFi | ✅ 已打通且已接入 GUI 第 9 按钮 **WIFI** 交互面板（`wmt-init` + 16 个 WMT/CONSYS 固件 + 内置 `gen4m`，支持触摸开关 `WIFI ON/OFF`、自动/手动 `SCAN`、`RECONN` 一键重连、点击开放/已保存热点直连；实测 5GHz 扫描、WPA2 连接、IPv4/IPv6 DHCP 与反复开关全通） |
| GPU 加速 | ❌ 无 musl 用户态 blob |

### 已知问题

**开机后 0-5 分钟交互偏慢，之后自愈。** 实测该时段负载从 9 升到 23（MTK 有
20+ 常驻驱动线程在初始化），但同期 100 次命令仍只要 110ms —— 是调度争抢，
不是渲染能力问题，用户态无法改善。

**拖动亮度条时极轻微撕裂。** 原因是协议为「一条命令一个连接」，真正的双缓冲
需要引入批次提交、重构协议层，已尝试三次全部失败（详见决策记录 §3.3），决定接受。
静态页面完全不受影响。

#### v1 是可信基线，后续功能都在其之上

`gfx/*.c` 从 v1 源码出发，逐步增加亮度、TTF、电池页、日志页、手势。
与 `archive/v1-known-good/` 的关系：

| 程序 | 与归档二进制对比 | 说明 |
|---|---|---|
| `panel` | 已扩展 | 亮度页、电池页（真实 VBUS + 充放电方向）、Wi-Fi 交互页、XFCE 桌面横竖屏启动页、日志页、手势、TTF 文字、批量发送 |
| `kms-display` | 已扩展 | `bright` 命令、TTF 渲染（`ttext`）、多行命令、未知命令日志、独立 `SOCK_DGRAM` 共享显存直刷通道（`/tmp/kms-fb.sock` + `/dev/shm/kms_fb.raw`，供 X11 桌面桥接使用） |
| `statusd` | 已扩展 | 文字改走 `ttext`（大小巧合相同，字节不同） |
| `kmsctl` | 字节完全相同 ✅ | 未受影响 |
| `tapd` | 字节完全相同 ✅ | 未受影响 |

还原过程中修正了若干偏离 v1 的真实功能差异（`text` 无颜色时的 token 解析、
两段式 `GETRESOURCES`、connector 选择规则、SETCRTC 失败路径的 `munmap`/`RMFB`）。

**归档目录只保存 v1 原始二进制**，用于验证"未改动的程序确实没变"。
新增功能必然让对应程序与归档不一致，这是预期的，验收时应检查：

```bash
# 未改动的程序必须仍与归档逐字节相同
cd gfx/dist && sha256sum -c ../../archive/v1-known-good/SHA256SUMS
# 会报 panel / kms-display 不一致，其余三个 OK —— 这就是正确状态

# 改动的程序则对比调用图，确认"只增不减"（没有误删原有分支）
```

#### 亮度是一次跨端改动（重要教训）

亮度不是只在 `panel` 里加个 UI 就能工作的：

```
panel  ──bright N──▶  kms-display  ──write──▶  /sys/class/leds/lcd-backlight/brightness
       (发命令)        (必须认识该命令)
```

还原 v1 时我把 `kms-display` 的 `bright` 分支删了，但下一轮又把 `panel` 的
发送逻辑加回来，结果：**面板 UI 完全正常、触摸命中正确、格式正确、
`kms-display` 日志里能打印 `kms: cmd='bright 120'`，但亮度毫无变化**——
因为 `handle_cmd` 的 `sscanf` 分支链里没有 `bright`，命令被静默丢弃。

为此补了两件事：

1. `handle_cmd` 末尾对未知命令打印 `kms: unknown cmd '<op>'`
2. `main` 里 `setvbuf(stderr, NULL, _IOLBF, 0)`——stderr 重定向到文件时默认全缓冲，
   日志滞后数秒，排查时会把"命令已到"误判成"命令没到"

2026-11-22 尝试在 v1 之上做的三处优化均已回退，原因记录在
母仓库 `docs/调研/RMX2111_图形界面与触摸实现.md` §九：

1. **panel/statusd 改长连接批量写** → 状态栏消失（服务端只 accept 一次就阻塞在 read，长连接占住唯一服务线程）
2. **socket 线程改 poll 多路复用** → panel 也无法启动（阻塞 socket 上 `for(;;)accept()` 会永久阻塞）
3. **亮度按钮坐标** → `BAR_X+700+300 = 1080`，超出屏幕

---

## 目录结构

```
linux_port-sdboot/
├── sdboot/                 启动链与 rootfs 构建
│   ├── build.sh            构建 boot.img（含 kernel/dtb 逐字节校验）
│   ├── mkalpine.sh         Alpine rootfs（--build 全量 / --gui 只更新图形栈）
│   ├── mkdebian.sh         Debian 12 (bookworm arm64) rootfs 构建脚本（含 XFCE 桌面与 reboot/poweroff 包装）
│   ├── debian_src/         Debian /init、debian-firstboot、start-xfce/stop-xfce、reboot/poweroff
│   ├── mkrootfs.sh         busybox 构建的 ext4 rootfs
│   ├── flash.sh            刷入 / 回滚 / 状态 / 读日志
│   ├── rndis-host.sh       宿主机 USB 网络配置
│   ├── addpkgs.py          离线下载 Alpine 包及依赖
│   ├── init.c              自建 init：framebuffer + USB 串口 + SD + loop + switch_root
│   ├── menu.c              音量键启动菜单
│   ├── wmt-init.c          MT6853 CONSYS/WMT 用户态初始化与 patch 守护进程（替代 wmt_loader + wmt_launcher）
│   ├── rootfs_src/         运行时脚本（/init、start-gui、gui-watchdog、ramroot、wifi-up）
│   ├── bench/              基准测试脚本
│   └── build/, out/        构建产物（不入库）
│
├── gfx/                    图形栈源码（全部静态 aarch64-musl）
│   ├── build.sh            交叉编译全部程序
│   ├── kms-display.c       常驻显示引擎（直写扫描缓冲 + /tmp/kms-fb.sock 共享内存直刷）
│   ├── x11-kms-bridge.c    X11(Xvfb) -> kms-display 脏矩形桥接 + evdev 多点触摸直通（支持旋转）
│   ├── panel.c             触摸控制面板（含亮度页、电池页、Wi-Fi 交互页）
│   ├── statusd.c           状态栏刷新守护
│   ├── kmsctl.c            命令行绘图工具
│   ├── tapd.c              触摸可视化
│   ├── kms-static.c        最小 KMS 验证程序
│   ├── fonts/              DejaVuSans TTF（装载到 /usr/share/fonts）
│   ├── third_party/        stb_truetype.h（单头文件，编进合成器）
│   └── tools/              宿主机离线预览工具
│
└── archive/v1-known-good/  实机验证可用的二进制快照（含 SHA256SUMS）
```

---

## 构建

依赖：LOS clang `clang-r547379`、musl sysroot、`compiler-rt`。
路径通过环境变量覆盖：`CLANG` / `SYSROOT` / `RT`。

```bash
# 1. 编译图形程序（输出到 gfx/dist/）与静态 Wi-Fi 初始化守护 wmt-init
bash gfx/build.sh
bash gfx/build.sh panel statusd        # 只构建指定目标
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -o gfx/dist/wmt-init sdboot/wmt-init.c && aarch64-linux-gnu-strip gfx/dist/wmt-init

# 2. 只更新图形栈/Wi-Fi 固件与脚本并重建 ext4 镜像（推荐，不动 python / 工具链）
bash sdboot/mkalpine.sh --gui

# 3. 设备内启动/连接 Wi-Fi（Alpine 需已装 iw 与 wpa_supplicant）
# /sbin/wifi-up
# /sbin/wifi-up connect "<SSID>" "<PSK>"   # 自动保存至 /etc/wpa_supplicant.conf
# /sbin/wifi-up reconnect                  # 重连已保存热点（面板 RECONN 按钮调用）
# /sbin/wifi-up off                        # 停 wpa/udhcpc、down wlan0 并关射频

# 4. 构建 boot.img（kernel/dtb 取自原厂备份，逐字节校验）
bash sdboot/build.sh

# 全量重建 rootfs（会清空，需显式确认）
FORCE_REBUILD=1 bash sdboot/mkalpine.sh --build
```

> `sdboot/build.sh` 从 `$HOST_ROOT/backup/critical/boot.img` 取原厂镜像，
> `$HOST_ROOT` 默认指向母工作区 `Realme_V5/`，可用环境变量覆盖。

---

## 刷入与回滚

```bash
# boot.img（fastboot，或 TWRP 里 dd 到 /dev/block/by-name/boot）
fastboot flash boot sdboot/build/boot_sdboot.img

# alpine.ext4（TWRP）
adb push sdboot/out/alpine.ext4 /tmp/alpine.ext4
adb shell 'mkdir -p /tmp/sd; mount -t vfat /dev/block/mmcblk0p1 /tmp/sd;
           dd if=/tmp/alpine.ext4 of=/tmp/sd/alpine.ext4 bs=1M; sync; umount /tmp/sd'

# 回滚到 Android（务必记住）
fastboot flash boot $HOST_ROOT/backup/critical/boot.img
```

---

## 关键约定

### DRM 资源生命周期（最重要）

CRTC 一旦开始扫描，就持有显存引用。以下操作会让面板断电、**只能重启恢复**：

```c
❌ SETCRTC(fb_id = 0)      // 触发 panel_disable()
❌ DESTROY_DUMB            // 释放正在扫描的显存
❌ RMFB                    // 删除正在使用的 framebuffer
```

**因此 `kms-display` 必须设计成永不退出的守护进程。**

### 必须遵守的顺序

```
先填充缓冲 → 再 SETCRTC       （否则首帧空白）
kms-display 常驻 → 不能被 kill
```

### socket 协议

`kms-display` 在 `/tmp/kms.sock` 上接受一行一条的命令：

```
rect X Y W H COLOR          矩形填充
frame X Y W H THICK COLOR   边框
line X Y W H COLOR          细线
text X Y SCALE [COLOR] TXT  8x8 点阵文字（保留兼容）
ttext X Y PIXELS [COLOR] TXT  TTF 文字，PIXELS 是字号像素高度
clear COLOR                 全屏填充
seek X Y W H                声明接下来重绘的区域（消除残影）
bright N                    背光 1..2047（自动夹紧）
diag                        回读扫描帧（诊断用）
quit                        仅调试，退出后黑屏
```

Alpine 的 busybox `nc` 不支持 `-U`，用 `kmsctl` 代替：

```sh
kmsctl rect 100 200 300 400 FF0000
kmsctl raw "rect 0 2060 1080 320 FF00FF"    # 任意命令透传
kmsctl diag                                 # 回读显存诊断
```

---

## 交互

| 操作 | 效果 |
|---|---|
| 轻点按钮 | 打开对应页面 |
| 水平滑动 | 右滑上一页，左滑下一页 |
| 长按按钮 | 打开该页 |
| 长按空白 | 回到首页 |
| 点亮度轨 | 直接设定亮度 |

手势阈值（`panel.c`）：`TAP_SLOP=24px`、`SWIPE_MIN=120px`、`LONGPRESS_MS=600ms`。

**点击判定用按下点，不是抬起点**。触摸稍有抖动时，用抬起点命中会在按钮边缘
误触发；`origin_x/origin_y` 只在 `SYN_REPORT` 确定一次，绝不随滑动更新。

---

## 诊断工具

镜像内 `/opt/kms/` 提供两个只读探针：

```sh
/opt/kms/probe_power   # 电池/充电：列出 power_supply 全部条目与属性值
/opt/kms/probe_wifi    # WiFi：驱动是否注册、combo 节点、固件是否存在
```

排障顺序建议：**先跑探针确认"现象"，再改代码**。

---

## 硬件实测参数

| 项目 | 值 |
|---|---|
| 显示 | DRM `card0`，DSI connector 28，1080×2400 @60/90Hz，pitch 4320 |
| 触摸 | `/dev/input/event2`（touchpanel），坐标 0..1079 / 0..2399 |
| 背光 | `/sys/class/leds/lcd-backlight/brightness`（**不是** `/sys/class/backlight`），上限 **2047** |
| 振动 | `/sys/class/leds/vibrator/` |
| 按键 | `/dev/input/event1`（mtk-kpd），VOL_DOWN=114 VOL_UP=115 POWER=116 |
| USB 串口 | `/dev/ttyGS0` ↔ 宿主 `/dev/ttyACM0` |
| USB 网络 | `rndis0` ↔ 宿主 `enx021122334466` |
| Wi-Fi | `gen4m` 内置 + `wmt-init`（SoC `0x6853` / A-die `0x6631` / `3c_1` 固件）；`CFG_SUPPORT_PERSIST_NETDEV=1` 下关机不注销 `wlan0`，需以 `/proc/net/wlan/country` 判断射频真实开关；`/sys/class/firmware/timeout` 需设为 `1` |
| GPU | `/dev/mali0` 存在，但无 musl 用户态 blob → 不可用 |
| 内存 | 7579 MB 总量，空闲约 7400 MB |

### 内核能力边界

```bash
CONFIG_VT                    not set   # 屏幕不能当终端
CONFIG_DEVMEM                not set
CONFIG_KEXEC                 not set   # 无法真正双引导
CONFIG_DRM_MEDIATEK          =y        # DRM/KMS 可用
CONFIG_LEDS_MTK_DISP         =y        # 背光经 LED class
CONFIG_MTK_GPU_SUPPORT       =y        # KMD 在，无用户态
CONFIG_INPUT_EVDEV           =y
CONFIG_USB_CONFIGFS_RNDIS    =y
```

---

## 字体渲染

文字用 **DejaVuSans TTF** 渲染，走 `stb_truetype`（单头文件，直接编进 `kms-display`），
保持"静态二进制、零运行时依赖"这个前提不破。

```
gfx/fonts/DejaVuSans.ttf        759 KB  -> /usr/share/fonts/DejaVuSans.ttf
gfx/third_party/stb_truetype.h  209 KB  -> 编进 kms-display（+31 KB 可执行体积）
```

合成器启动时把字体读进内存，逐字形渲染并做 alpha 混合。找不到字体时打印
`kms: TTF font unavailable`，`ttext` 命令静默失效，8x8 点阵的 `text` 仍可用，
不会白屏。

### 字号约定

客户端用 `ttext X Y PIXELS [COLOR] TEXT`，`PIXELS` 是**像素高度**。
`panel`/`statusd` 保留原来的缩放系数 `s`，内部按 `PIXELS = 8*s` 换算，
所以布局坐标不需要改。

### 宽度估算（居中用）

`panel.c` 里的 `text_w()` 用内置字宽表计算文本宽度，用于按钮文字居中。
表里的数值取自 `stbtt_GetCodepointHMetrics` 的原始单位，换算时有两个坑：

1. **分母是 `asc - desc`，不是 `unitsPerEm`。**
   `stbtt_ScaleForPixelHeight(px)` 返回 `px / (asc - desc)`；
   DejaVuSans 是 `asc=1901, desc=-483` → 分母 **2384**。
   用 `unitsPerEm`(2048) 会让宽度高估约 16%，文字明显偏左。
2. **advance 表比实际排版略宽约 3.5%**，需乘 `965/1000` 校准。

校准后所有 UI 字符串误差 ≤ 3px。

### 离线预览

刷机前可以在宿主机上目视确认字形：

```bash
cc -O2 -lm -o gfx/tools/ttf_preview gfx/tools/ttf_preview.c
./gfx/tools/ttf_preview gfx/fonts/DejaVuSans.ttf "RMX2111 SD-BOOT battery 87%" 44
# 输出 ttf_preview.ppm
```

---

## 交叉编译要点

**必须静态链接。** LOS 工具链把 musl libc 命名为 `libc_musl.so`，Alpine 里叫
`libc.musl-aarch64.so.1`，动态链接会报 `Error loading shared library libc_musl.so`。

```bash
$CLANG --target=aarch64-linux-musl --sysroot=$SYSROOT \
       -static -O2 -rtlib=compiler-rt --unwindlib=none \
       -o out src.c "$RT"
```

DRM ioctl 的 `ptr` / `count` 必须**严格配对**——第二次调用前若不重置所有
`*_ptr` 与 `count_*`，内核会往地址 0 写入并返回 `EFAULT`（`Bad address`）。

---

## 延伸阅读

母仓库的 [SD-Boot 决策记录](../docs/调研/RMX2111_SD-Boot决策记录.md) 记录了：

- 可直接写进代码的硬件实测值
- DRM 三条铁律及其代价
- **被推翻过的 7 个结论**（含 WiFi 的三次判断、双缓冲的三次失败）
- 验证方法的有效性对比（哪些能抓问题、哪些只是自我安慰）
- 当前所有阻塞的真实代价

**动这个仓库之前建议先读一遍。**

---

## 演进原则

基于 2026-11-22 的回归与还原过程：

### 1. 二进制即真相

设备上跑的是二进制。**当源码与二进制不一致时，以二进制为准反推源码**，
不要假设源码是对的——否则会把未验证的改动当成已验证的基线继续叠加。

还原时用到的逐级比对，每级成本递增、定位精度递增：

```bash
# 1. 文件大小 + 特征串（几秒钟，先确认"这是不是我要的版本"）
ls -l gfx/dist/panel; strings gfx/dist/panel | grep -c BRIGHT

# 2. .rodata 逐字节（字符串常量差异）
# 3. nm -S（哪个函数大小不同）
nm -S --size-sort a | grep ' t '
# 4. 反汇编调用图（语义差异：调了哪些函数、各几次）
# 5. cmp 逐字节（完全一致）
cmp a b
```

`strings` + `nm -S` 这两步常能直接指出问题，比通读反汇编快一个数量级。

### 2. 字节比对能发现语义缺陷

本仓库的 v1 还原中，4 个真实 bug 有 2 个是**纯靠符号大小与调用图比对**发现的
（`text` 命令 `atoi` 次数、`SETCRTC` 失败路径缺 `munmap`），读代码和跑功能都没暴露。

**改动后请验证其余程序的编译产物仍与归档逐字节相同**，以此证明改动没有意外波及：

```bash
bash gfx/build.sh
cd gfx/dist && sha256sum -c ../../archive/v1-known-good/SHA256SUMS
```

### 3. 一次只改一处

不要把连接模型、循环语义、内存布局放进同一个提交。任何一处出错都表现为
"命令没反应"，互相掩盖，无法定位。

### 4. 协议层改动必须两端同步验证

客户端改成批量发送时，服务端的连接模型也要一起评估。只改一端会出现
"某类客户端突然没反应"，而失败点在一百行之外。

### 5. 布局要有约束，测量要交叉验证

坐标应由「内容区 + 内边距 + 栅格」计算，不要手写魔法数字。
从照片/日志反推的尺寸必须与代码常量核对后才能作为决策依据。

### 6. 先确认"跑的是哪个版本"，再谈"为什么不对"

本轮多次出现"命令没反应"，一度怀疑 socket 协议，实际只是镜像未更新。
排查前先跑：

```sh
ls -l /opt/kms/                                   # 对照归档大小
strings /opt/kms/panel | grep -c BRIGHT           # 新版有、v1 为 0
```