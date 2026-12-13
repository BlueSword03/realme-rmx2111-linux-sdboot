# 内核源码补丁记录

下文的 **10 项补丁（`#1–#10`）已全部纳入内核仓库
`sanba0519-OPPO-Realme_kernel_4.14_MT6853` 的 git 版本控制**，
不再需要手工打补丁：

- **`#1–#5`**（Mali `vm_fault_t`、`mtk_dcm.h`、`kree/mem.h`、`selection.c`、`mtk_drm_gem.c`）：
  commit **`8dcf558cb`**（2026-12-13，`rmx2111-linux: 内核 4.14 编译修复与 DRM GEM 非 ION 回退（补丁 #1–#5）`）
- **`#6–#9`**（`oplus_charger` 标准 power_supply、`leds-mtk-disp` 标准 backlight、`mtk_dsi` DPMS 唤醒、`backlight.c` 判空）：
  commit **`8dddbad10`**（2026-12-07，`rmx2111-linux: 适配标准 power_supply/backlight ABI、DSI DPMS 唤醒与 backlight 空指针修复`）

> **单列说明：`virt/kvm/arm/mmio.c`（KVM ISV=0 MMIO 处理）属于 KVM/DroidVM 线
> 的独立补丁，不属于本文件描述的 SD-Boot 9 项内核补丁。** 它已在同一内核仓库
> 单独提交为 **`8156faa45`**（2026-12-13），详见下文「附：KVM 线独立补丁」。
>
> 另有 CI 构建修复 commit **`2945fc106`**（`.github/workflows/Build Kernel.yml`，
> 构建前强制开启并硬校验 SELinux permissive 开关），属构建配置改动，
> 同样不计入 9 项补丁。

本文件保留每项补丁的**原理、症状与人工核对方法**，用于换内核树（如上游
`b026ccc37` 等基线）时的逐项核对；正常情况下直接 checkout 上述 commit 即可。

---

## 1. vm_fault_t 兼容（Mali）

**文件**：`drivers/misc/mediatek/gpu/gpu_mali/mali_valhall/mali-r32p1/drivers/gpu/arm/midgard/mali_kbase_mem_linux.h`

**位置**：文件顶部 `#define _KBASE_MEM_LINUX_H_` 之后

```c
/* 兼容层：vm_fault_t 是 Linux 4.17 才引入的类型。
 * 这个 Mali 驱动（r32p1）是给更新的内核写的，但本地内核是 4.14，
 * 而 4.14 的 vm_fault 处理函数返回的是 int。 */
#include <linux/version.h>
#if (KERNEL_VERSION(4, 17, 0) > LINUX_VERSION_CODE)
typedef int vm_fault_t;
#endif
```

**不修的症状**：`error: unknown type name 'vm_fault_t'`（83 处）

---

## 2. mtk_dcm.h 补平台分支

**文件**：`drivers/misc/mediatek/base/power/include/mtk_dcm.h`

**改法**：在 `#if defined(CONFIG_MACH_MT6739) || ...` 的条件里追加：

```c
	|| defined(CONFIG_MACH_MT6833) \
	|| defined(CONFIG_MACH_MT6853) \
	|| defined(CONFIG_MACH_MT6873) \
	|| defined(CONFIG_MACH_MT6877) \
	|| defined(CONFIG_MACH_MT6885) \
	|| defined(CONFIG_MACH_MT6893)
```

**不修的症状**：`#error NO corresponding project of mtk_dcm.h header file can be found!!!`

**依据**：`dcm_v1/` 下实际有 10 个平台的目录，且它们的 `mtk_dcm_autogen.c`
都 `#include <mtk_dcm.h>`，只是入口头文件漏了分支。

---

## 3. kree/mem.h 补 kconfig.h

**文件**：`drivers/misc/mediatek/geniezone/public/kree/mem.h`

**改法**：在 `#define __KREE_MEM_H__` 之后加：

```c
#include <linux/kconfig.h>
```

**不修的症状**：`IS_ENABLED()` 未定义 → 预处理为 0 → 整个类型定义块被跳过 →
`KREE_SESSION_HANDLE` / `KREE_SHAREDMEM_*` / `TZ_RESULT` 全部未定义。

**注意**：这一处**单独的修复不生效**，还必须配合把 `geniezone/public`
提到 `-I` 首位（见 `build-kernel.sh` 的 prepare 阶段），
否则命中的是 `mt-plat/trustzone/kree/mem.h`，而它的条件是
`IN_HOUSE_TEE || TRUSTY`，本机都不满足。

---

## 4. `selection.c` 重复定义 `set_selection`（开启 `CONFIG_VT=y` 时）

**文件**：`drivers/tty/vt/selection.c`

**原因**：上游合并 CVE-2020-8648（加 `sel_lock` 互斥锁）时误保留了下方旧版无锁的 `set_selection()`；原厂 Android 默认 `CONFIG_VT=n` 未编译该文件，开启 `CONFIG_VT=y` 后会报 `error: redefinition of 'set_selection'`。

**改法**：保留带 `mutex_lock(&sel_lock)` 的新版 `set_selection()`（第 338–349 行），删除其后重复的无锁 `set_selection()` 定义（原第 351–361 行）。

---

## 5. DRM GEM PRIME 非 ION dma-buf 回退（Wayland / wlroots）

**文件**：`drivers/gpu/drm/mediatek/mtk_drm_gem.c`

**原因**：`phoc`/`wlroots` 导出标准 GEM/dumb dma-buf 并通过 `PRIME_FD_TO_HANDLE` 重新导入时，`mtk_gem_ion_import_dma_buf()` 会对非 ION buffer 返回错误，导致 `mtk_gem_prime_import()` 直接失败。

**改法**：ION 导入失败时安全回退到通用 `drm_gem_prime_import()`，同时补齐 `IS_ERR(handle)` 检查与错误路径句柄释放。

---

## 6. 标准 Linux `power_supply` ABI 适配（`oplus_charger.std_psy=1`）

**文件**：`drivers/power/oplus/oplus_charger.c`

**原因**：OPLUS 原厂驱动为兼容 Android HAL，`voltage_now`/`current_now`/`current_max` 以 mV/mA 上报，`charge_now` 实际返回 VBUS 电压（mV），直接喂给 Debian 原生 `upower` 会导致电量与电压异常。

**改法**：新增内核 cmdline 开关 `oplus_charger.std_psy=1`（默认 0，不影响原厂 Android），开启时将 `voltage_now`/`voltage_min` 换算为 µV、`current_now`/`current_max` 换算为 µA，并按 `ui_soc * batt_fcc * 10` 上报与 `charge_full` 一致的 `charge_now`/`charge_counter`（µAh）。

---

## 7. 标准 `/sys/class/backlight/lcd-backlight` 与 DPMS 亮屏背光恢复（`leds_mtk_disp.std_bl=1`）

**文件**：`drivers/misc/mediatek/leds/leds-mtk-disp.c`

**改法**：
- 新增 `leds_mtk_disp.std_bl=1`，同步注册标准 `/sys/class/backlight/lcd-backlight`（`max_brightness=4095`）并与 `leds/lcd-backlight` 双向同步；
- 提供 `mtk_disp_leds_restore_backlight()` / `mtk_disp_leds_cancel_restore()` 钩子，在 DRM 亮屏后延时 80 ms 重置 `brightness`/`conf.level` 缓存并重发 `lcm_setbacklight_cmdq`，解决 NT36672C 面板下电再上电后内部背光寄存器归零的问题。

---

## 8. DRM DPMS 唤醒补发触屏 `FB_BLANK_UNBLANK`（`rmx_linux_dpms=1`）

**文件**：`drivers/gpu/drm/mediatek/mtk_dsi.c`

**改法**：新增 `rmx_linux_dpms=1`，在 `mtk_output_dsi_disable()` 中取消挂起的背光恢复并失效背光缓存；在 `mtk_output_dsi_enable()` 非 Doze 正常唤醒后补发 `FB_EARLY_EVENT_BLANK` / `FB_EVENT_BLANK`（`FB_BLANK_UNBLANK`）以唤醒 Novatek 触屏并触发背光恢复。

---

## 9. `backlight.c` `fb_notifier_callback` 空指针判空修复

**文件**：`drivers/video/backlight/backlight.c`

**原因**：MTK 面板驱动在 `lcm_disable` 等路径发送 `fb_notifier_call_chain` 时 `event.info = NULL`；Linux 4.14 原生 `backlight.c` 未判空即解引用 `evdata->info->node`，注册 `backlight` 类设备后一息屏即触发内核空指针 panic。

**改法**：在 `fb_notifier_callback()` 访问 `evdata->info->node` 前增加 `if (!evdata || !evdata->info) return 0;`。

---

## 10. 按需开启 `DRIVER_RENDER`（`rmx_drm_render=1`）— `/dev/dri/renderD128`

**文件**：`drivers/gpu/drm/mediatek/mtk_drm_drv.c`

**提交**：**`d9c2c9222`**（2026-12-13，`rmx2111-linux: 补丁 #10 —— cmdline 开关按需开启
DRIVER_RENDER（/dev/dri/renderD128）`），内核 **`#13`** 即由该提交编译。

**原因**：`mtk_drm_driver.driver_features` 原为
`DRIVER_MODESET | DRIVER_GEM | DRIVER_PRIME | DRIVER_ATOMIC`，没有 `DRIVER_RENDER`。
`drm_dev_alloc()` 因此从不分配 render minor，`/dev/dri/renderD128` 永远不存在；
wlroots 的 `gles2` 渲染器 / GBM / `vkcube-wayland` 拿不到 render 节点，
`libvulkan_malisx2` 也就没有可用的 dma-buf 导出路径。

**改法（保持零影响隔离）**：
- 新增 `core_param(rmx_drm_render, ...)`，默认 `0`；
- 只在 `mtk_drm_bind()` 里、`drm_dev_alloc()` **之前**调用
  `mtk_drm_apply_render_feature()`，当且仅当 cmdline 带 `rmx_drm_render=1` 时
  执行 `mtk_drm_driver.driver_features |= DRIVER_RENDER`；
- 不带该参数时 `driver_features` 与原厂 / `#12` **逐位一致**，render minor
  既不分配也不注册，原厂 Android 13 使用同一个 `#13` 内核时零行为差异。

**ioctl 核查结论（无需改动）**：`mtk_ioctls[]` 中 GEM/PRIME 相关项已带
`DRM_RENDER_ALLOW`；核心 ioctl 在 `drivers/gpu/drm/drm_ioctl.c` 里同样已带：
`DRM_IOCTL_VERSION`（`DRM_UNLOCKED|DRM_RENDER_ALLOW|DRM_CONTROL_ALLOW`）、
`DRM_IOCTL_GET_CAP`、`DRM_IOCTL_GEM_CLOSE`、
`DRM_IOCTL_PRIME_HANDLE_TO_FD`、`DRM_IOCTL_PRIME_FD_TO_HANDLE`。

**实机验证（内核 `#13`）**：
```text
$ uname -a
Linux rmx2111-debian 4.14.186-by-sanba-coolapk@sanba #13 SMP PREEMPT ... aarch64
$ grep -o 'rmx_drm_render=1' /proc/cmdline
rmx_drm_render=1
$ ls -l /dev/dri/
crw-rw----  1 root video 226,   0 card0
crw-rw----  1 root video 226, 128 renderD128
$ su rmx -c 'test -r /dev/dri/renderD128 && test -w /dev/dri/renderD128 && echo OK'
OK
```

---

## 应用方式

**首选：直接 checkout 内核仓库里的提交**

```bash
K=/home/bluesword/Projects/Realme_V5/sanba0519-OPPO-Realme_kernel_4.14_MT6853
cd "$K"
git log --oneline -n 5        # 应能看到 d9c2c9222 / 2945fc106 / 8156faa45 / 8dcf558cb / 8dddbad10
git show 8dcf558cb --stat     # 补丁 #1–#5
git show 8dddbad10 --stat     # 补丁 #6–#9
```

若换了内核基线（例如重新拉取上游分支），可把这两段改动 cherry-pick 过去：

```bash
git cherry-pick 8dddbad10 8dcf558cb
```

**核对：确认 9 项补丁都在**

```bash
K=/home/bluesword/Projects/Realme_V5/sanba0519-OPPO-Realme_kernel_4.14_MT6853

# #1–#5
grep -n "typedef int vm_fault_t" \
  $K/drivers/misc/mediatek/gpu/gpu_mali/mali_valhall/mali-r32p1/drivers/gpu/arm/midgard/mali_kbase_mem_linux.h
grep -n "CONFIG_MACH_MT6853" \
  $K/drivers/misc/mediatek/base/power/include/mtk_dcm.h
grep -n "linux/kconfig.h" \
  $K/drivers/misc/mediatek/geniezone/public/kree/mem.h
grep -c "^int set_selection(" $K/drivers/tty/vt/selection.c    # 应为 1（旧版无锁副本已删除）
grep -n "fallback to drm_gem_prime_import" \
  $K/drivers/gpu/drm/mediatek/mtk_drm_gem.c

# #6–#9
grep -n "oplus_charger.std_psy"        $K/drivers/power/oplus/oplus_charger.c
grep -n "leds_mtk_disp.std_bl"         $K/drivers/misc/mediatek/leds/leds-mtk-disp.c
grep -n "rmx_linux_dpms"               $K/drivers/gpu/drm/mediatek/mtk_dsi.c
grep -n "if (!evdata || !evdata->info)" $K/drivers/video/backlight/backlight.c

# #10
grep -n "rmx_drm_render"              $K/drivers/gpu/drm/mediatek/mtk_drm_drv.c
```

十处都应该有条输出。

---

## 附：KVM 线独立补丁（`virt/kvm/arm/mmio.c`，**不属于 SD-Boot 9 项**）

**提交**：`8156faa45`（2026-12-13，`KVM: arm64: 处理 ISV=0 的 MMIO 异常并旁听客体串口（DroidVM/KVM 线）`）

**文件**：`virt/kvm/arm/mmio.c`

**原因**：`io_mem_abort()` 在 data abort syndrome 的 `ISV=0`（典型是 `LDP`/`STP`
或 acquire/release 类访存）时原先直接 `kvm_err()` + `return -ENOSYS`，客体
（crosvm 里的 UEFI/Linux）在这些访存上直接崩溃。

**改法**：
- 按 `WnR` 位分流：写 → `kvm_skip_instr()` 跳过 4 字节定长指令并返回 1（该次写被静默丢弃，仅打印 ipa/hsr/pc）；读 → `kvm_inject_dabt()` 注入 Data Abort 交还客体处理；
- 附带调试用的**客体串口旁听**：命中 `0x09000000–0x09000fff` 的写按行 `pr_info("GUEST-UART: ...")` 输出到宿主 dmesg，用于 crosvm 侧未接 UART 时观察客体启动日志（该功能默认始终开启，属纯调试辅助）。

**说明**：该补丁服务于 KVM / DroidVM 虚拟化线，与 SD-Boot 启动链无关，
因此不计入上文 9 项；但同样已纳入内核仓库版本控制，无需手工重打。
