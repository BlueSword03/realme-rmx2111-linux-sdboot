# 内核源码补丁记录

这 3 处改动直接在 `sanba0519-OPPO-Realme_kernel_4.14_MT6853/` 里，
不在本仓库内（内核树没有版本控制）。

**换内核树或重新拉取源码后，必须重新应用这三处，否则编译过不去。**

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

## 应用方式

改动很小，直接改文件即可，不值得维护 patch 文件。改完确认：

```bash
K=/path/to/sanba0519-OPPO-Realme_kernel_4.14_MT6853

grep -n "typedef int vm_fault_t" \
  $K/drivers/misc/mediatek/gpu/gpu_mali/mali_valhall/mali-r32p1/drivers/gpu/arm/midgard/mali_kbase_mem_linux.h

grep -n "CONFIG_MACH_MT6853" \
  $K/drivers/misc/mediatek/base/power/include/mtk_dcm.h

grep -n "linux/kconfig.h" \
  $K/drivers/misc/mediatek/geniezone/public/kree/mem.h
```

三处都应该有条输出。