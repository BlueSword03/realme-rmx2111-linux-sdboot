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