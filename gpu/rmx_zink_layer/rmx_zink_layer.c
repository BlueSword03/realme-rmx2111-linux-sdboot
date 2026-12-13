/* rmx_zink_layer.c - Thread-safe Vulkan compatibility layer for Mesa 22.3 Zink
 * on top of malisx2 (Mali-G57 MC3 / MT6853 4.14 mtk mali_kbase + ION).
 *
 * What it bridges:
 * 1. Exposes Vulkan 1.1/1.2 core-promoted extension names required by Mesa 22.3 Zink
 *    (VK_KHR_imageless_framebuffer, VK_KHR_descriptor_update_template,
 *     VK_KHR_maintenance2, VK_KHR_maintenance3) and aliases *KHR entry points.
 * 2. Hides extensions via RMX_HIDE_EXTS (default: VK_KHR_dynamic_rendering, which
 *    Mesa 22.3 Zink mis-renders on malisx2; classic VkRenderPass renders pixel-perfect).
 * 3. Translates exportable dma-buf memory allocations into MTK /dev/ion allocations
 *    imported into malisx2 via VkImportMemoryFdInfoKHR, because MTK 4.14 mali_kbase
 *    has no kbase dma-buf export ioctl and ONLY imports ION-exported dma-bufs
 *    (ION_HEAP_TYPE_MULTIMEDIA = 1<<10, fallback ION_HEAP_TYPE_SYSTEM = 1<<0).
 * 4. Maps OPAQUE_FD (0x1) -> DMA_BUF (0x200) in vkGetMemoryFdKHR so Mesa Zink's
 *    handle export succeeds cleanly on ION-backed allocations.
 * 5. Reports VK_EXT_physical_device_drm DRM properties (Phase 2).  Mesa zink's
 *    choose_pdev() -> zink_get_display_device() only accepts a physical device
 *    whose VkPhysicalDeviceDrmPropertiesEXT.renderMajor/renderMinor equal the
 *    dev_t of the render node behind the GBM fd.  malisx2 never fills that
 *    struct, so the chain returns zeros and zink dies with
 *    "MESA: error: ZINK: failed to choose pdev" no matter what fd is used.
 *    We synthesise the values from /dev/dri/{card,renderD}* stat() data.
 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <dirent.h>
#include <unistd.h>

typedef int32_t VkResult;
typedef uint32_t VkFlags;
typedef void *VkInstance, *VkPhysicalDevice, *VkDevice;
typedef uint64_t VkDeviceMemory, VkImage, VkBuffer;
typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (*PFN_vkGetInstanceProcAddr)(VkInstance, const char *);
typedef PFN_vkVoidFunction (*PFN_vkGetDeviceProcAddr)(VkDevice, const char *);

typedef struct { char extensionName[256]; uint32_t specVersion; } VkExtensionProperties;
typedef struct { uint32_t sType; const void *pNext; } VkBaseInStructure;
typedef struct { uint32_t sType; const void *pNext; uint64_t allocationSize; uint32_t memoryTypeIndex; } VkMemoryAllocateInfo;
typedef struct { uint32_t sType; const void *pNext; VkImage image; VkBuffer buffer; } VkMemoryDedicatedAllocateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t handleTypes; } VkExportMemoryAllocateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t handleType; int fd; } VkImportMemoryFdInfoKHR;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t deviceMask; } VkMemoryAllocateFlagsInfo;
typedef struct { uint32_t sType; const void *pNext; VkDeviceMemory memory; uint32_t handleType; } VkMemoryGetFdInfoKHR;

typedef struct VkLayerInstanceLink_ {
    struct VkLayerInstanceLink_ *pNext;
    PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
    void *pfnNextGetPhysicalDeviceProcAddr;
} VkLayerInstanceLink;

typedef struct {
    uint32_t sType; const void *pNext; int function;
    union { VkLayerInstanceLink *pLayerInfo; void *pad[4]; } u;
} VkLayerInstanceCreateInfo;

typedef struct VkLayerDeviceLink_ {
    struct VkLayerDeviceLink_ *pNext;
    PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr pfnNextGetDeviceProcAddr;
} VkLayerDeviceLink;

/* VkPhysicalDeviceDriverProperties (Vulkan 1.2 core) */
#define ST_PHYS_DEV_DRIVER_PROPS 1000196000u
typedef struct {
    uint32_t sType; const void *pNext;
    uint32_t driverID;
    char driverName[256];
    char driverInfo[256];
    uint32_t conformanceVersion[4];
} VkPhysicalDeviceDriverProps;

typedef struct { uint32_t sType; const void *pNext; } VkBaseOutStructure;

/* VkPhysicalDeviceDrmPropertiesEXT */
#define ST_PHYS_DEV_DRM 1000353000u
typedef struct {
    uint32_t sType; const void *pNext;
    uint32_t hasPrimary; uint32_t hasRender;
    int64_t primaryMajor, primaryMinor;
    int64_t renderMajor, renderMinor;
} VkPhysicalDeviceDrmPropertiesEXT;

typedef struct {
    uint32_t sType; const void *pNext; int function;
    union { VkLayerDeviceLink *pLayerInfo; void *pad[4]; } u;
} VkLayerDeviceCreateInfo;

/* ------------------------------------------------------------------ */
/* VK_EXT_physical_device_drm support (Phase 2, see header comment #5) */
/* ------------------------------------------------------------------ */

static int g_drm_major, g_drm_minor;        /* render node dev_t        */
static int g_prim_major = -1, g_prim_minor = -1;
static int g_drm_probed;

static void probe_drm_nodes(void)
{
    DIR *d;
    struct dirent *e;
    struct stat st;
    char path[300];

    if (g_drm_probed)
        return;
    g_drm_probed = 1;

    d = opendir("/dev/dri");
    if (!d)
        return;
    while ((e = readdir(d))) {
        unsigned maj, min;
        if (strncmp(e->d_name, "renderD", 7) == 0) {
            snprintf(path, sizeof(path), "/dev/dri/%s", e->d_name);
            if (!stat(path, &st)) {
                maj = major(st.st_rdev);
                min = minor(st.st_rdev);
                if (!g_drm_major || (int)min < g_drm_minor) {
                    g_drm_major = (int)maj;
                    g_drm_minor = (int)min;
                }
            }
        } else if (strncmp(e->d_name, "card", 4) == 0) {
            snprintf(path, sizeof(path), "/dev/dri/%s", e->d_name);
            if (!stat(path, &st) && g_prim_major < 0) {
                g_prim_major = (int)major(st.st_rdev);
                g_prim_minor = (int)minor(st.st_rdev);
            }
        }
    }
    closedir(d);

    if (getenv("RMX_VK_LOG"))
        fprintf(stderr, "[rmx-vk] drm props: render=%d/%d primary=%d/%d\n",
                g_drm_major, g_drm_minor, g_prim_major, g_prim_minor);
}

static PFN_vkVoidFunction (*g_next_gpd_props2)(VkPhysicalDevice, void *);

static void my_GetPhysicalDeviceProperties2(VkPhysicalDevice pd, void *props2)
{
    VkBaseOutStructure *b = (VkBaseOutStructure *)props2;

    if (g_next_gpd_props2)
        g_next_gpd_props2(pd, props2);

    probe_drm_nodes();

    for (VkBaseOutStructure *cur = (VkBaseOutStructure *)b->pNext; cur;
         cur = (VkBaseOutStructure *)cur->pNext) {
        if (cur->sType != ST_PHYS_DEV_DRM)
            continue;
        VkPhysicalDeviceDrmPropertiesEXT *dp =
            (VkPhysicalDeviceDrmPropertiesEXT *)cur;

        /* Only override when the driver left the struct zeroed. */
        if (dp->hasRender || dp->renderMajor || dp->renderMinor)
            continue;
        if (!g_drm_major)
            continue;

        dp->hasPrimary = (g_prim_major >= 0);
        dp->primaryMajor = g_prim_major;
        dp->primaryMinor = g_prim_minor;
        dp->hasRender = 1;
        dp->renderMajor = g_drm_major;
        dp->renderMinor = g_drm_minor;
    }

    /*
     * Optional driver-ID spoof (RMX_SPOOF_DRIVER_ID=turnip).
     *
     * Mesa zink decides whether a dma-buf whose modifier is
     * DRM_FORMAT_MOD_INVALID may be treated as LINEAR in
     * zink_resource_from_handle().  Only a hard-coded allow-list of
     * VkDriverId values gets that swap; ARM_PROPRIETARY (malisx2) is not on
     * it, so any INVALID-modifier buffer - which is exactly what wlroots
     * advertises when it cannot negotiate modifiers - makes zink bail with
     * "display server does not support DRI3 modifiers and driver cannot
     * handle INVALID<->LINEAR" and the compositor dies.
     *
     * malisx2 only supports DRM_FORMAT_MOD_LINEAR anyway, so INVALID and
     * LINEAR are the same thing here.  Reporting TURNIP (also a Mesa
     * driver id) opts into that swap.  Opt-in only, never by default.
     */
    const char *spoof = getenv("RMX_SPOOF_DRIVER_ID");
    if (spoof && (!strcmp(spoof, "turnip") || !strcmp(spoof, "1"))) {
        for (VkBaseOutStructure *cur = (VkBaseOutStructure *)b->pNext; cur;
             cur = (VkBaseOutStructure *)cur->pNext) {
            if (cur->sType != ST_PHYS_DEV_DRIVER_PROPS)
                continue;
            VkPhysicalDeviceDriverProps *dp = (VkPhysicalDeviceDriverProps *)cur;
            if (dp->driverID != 18 /* VK_DRIVER_ID_MESA_TURNIP */) {
                dp->driverID = 18;
                if (getenv("RMX_VK_LOG"))
                    fprintf(stderr, "[rmx-vk] spoofed driverID -> TURNIP\n");
            }
        }
    }
}

typedef struct {
    uint32_t sType; const void *pNext; VkFlags flags;
    uint32_t queueCreateInfoCount; const void *pQueueCreateInfos;
    uint32_t enabledLayerCount; const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount; const char *const *ppEnabledExtensionNames;
    const void *pEnabledFeatures;
} VkDeviceCreateInfo;

#define ST_MEM_ALLOC_FLAGS 1000060000u
#define ST_EXPORT_MEM      1000072002u
#define ST_IMPORT_FD       1000074000u
#define ST_DEDICATED       1000127001u
#define HT_OPAQUE_FD       0x001u
#define HT_DMABUF          0x200u

static PFN_vkGetInstanceProcAddr g_next_gipa;
static PFN_vkGetDeviceProcAddr   g_next_gdpa;
static VkResult (*g_next_enum_dev_ext)(VkPhysicalDevice, const char *, uint32_t *, VkExtensionProperties *);
static VkResult (*g_next_alloc_mem)(VkDevice, const VkMemoryAllocateInfo *, const void *, VkDeviceMemory *);
static VkResult (*g_next_get_mem_fd)(VkDevice, const VkMemoryGetFdInfoKHR *, int *);

static int g_log;
static pthread_mutex_t g_ion_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_ion_fd = -2;

/*
 * Imported-memory bookkeeping.  When a dma-buf is imported we remember the
 * original fd so that vkGetMemoryFdKHR can hand a dup() of it back: malisx2
 * refuses to export memory that it itself imported without an export handle,
 * but re-exporting the *same* dma-buf is exactly what Mesa's zink does when
 * it wraps a wlroots swapchain image.
 */
#define RMX_IMPORT_MAX 256
static struct { VkDeviceMemory mem; int fd; } g_imports[RMX_IMPORT_MAX];
static pthread_mutex_t g_import_lock = PTHREAD_MUTEX_INITIALIZER;

static void import_track(VkDeviceMemory mem, int fd)
{
    pthread_mutex_lock(&g_import_lock);
    for (int i = 0; i < RMX_IMPORT_MAX; i++) {
        if (g_imports[i].mem == 0) {
            g_imports[i].mem = mem;
            g_imports[i].fd = fd;
            break;
        }
    }
    pthread_mutex_unlock(&g_import_lock);
}

static int import_lookup(VkDeviceMemory mem)
{
    int fd = -1;
    pthread_mutex_lock(&g_import_lock);
    for (int i = 0; i < RMX_IMPORT_MAX; i++) {
        if (g_imports[i].mem == mem) {
            fd = g_imports[i].fd;
            break;
        }
    }
    pthread_mutex_unlock(&g_import_lock);
    return fd;
}

static void import_forget(VkDeviceMemory mem)
{
    pthread_mutex_lock(&g_import_lock);
    for (int i = 0; i < RMX_IMPORT_MAX; i++) {
        if (g_imports[i].mem == mem) {
            g_imports[i].mem = 0;
            g_imports[i].fd = -1;
            break;
        }
    }
    pthread_mutex_unlock(&g_import_lock);
}

static const char *EXTRA_EXTS[] = {
    "VK_KHR_imageless_framebuffer",
    "VK_KHR_descriptor_update_template",
    "VK_KHR_maintenance2",
    "VK_KHR_maintenance3",
    "VK_EXT_physical_device_drm",
    "VK_EXT_queue_family_foreign",
};
#define NUM_EXTRA 6

static int is_extra_ext(const char *n) {
    for (int i = 0; i < NUM_EXTRA; i++)
        if (!strcmp(n, EXTRA_EXTS[i])) return 1;
    return 0;
}

/* Legacy MTK 4.14 ION handle ioctl ABI (drivers/staging/android/uapi/ion.h). */
struct ion_alloc {
    size_t len;
    size_t align;
    unsigned int heap_id_mask;
    unsigned int flags;
    int handle;
};
struct ion_fd_data { int handle; int fd; };
struct ion_handle_data { int handle; };

#define ION_IOC_ALLOC _IOWR('I', 0, struct ion_alloc)
#define ION_IOC_FREE  _IOWR('I', 1, struct ion_handle_data)
#define ION_IOC_SHARE _IOWR('I', 4, struct ion_fd_data)

static int ion_alloc_dmabuf(uint64_t size, uint64_t *real_size) {
    pthread_mutex_lock(&g_ion_lock);
    if (g_ion_fd == -2)
        g_ion_fd = open("/dev/ion", O_RDWR | O_CLOEXEC);
    int ifd = g_ion_fd;
    pthread_mutex_unlock(&g_ion_lock);
    if (ifd < 0) return -1;

    const char *hm = getenv("RMX_ION_HEAPS");
    unsigned masks[2] = { 1u << 10, 1u << 0 }; /* MTK MULTIMEDIA (10), fallback SYSTEM (0) */
    if (hm && *hm) masks[0] = (unsigned)atoi(hm);

    size = (size + 4095ull) & ~4095ull;
    if (size == 0) size = 4096;

    for (int i = 0; i < 2; i++) {
        struct ion_alloc a = { (size_t)size, 4096, masks[i], 0, -1 };
        if (ioctl(ifd, ION_IOC_ALLOC, &a) < 0) {
            if (g_log) fprintf(stderr, "[rmx-vk] ION alloc mask=0x%x size=%llu failed: %s\n",
                               masks[i], (unsigned long long)size, strerror(errno));
            continue;
        }
        struct ion_fd_data f = { a.handle, -1 };
        int rc = ioctl(ifd, ION_IOC_SHARE, &f);
        struct ion_handle_data h = { a.handle };
        ioctl(ifd, ION_IOC_FREE, &h);
        if (rc < 0 || f.fd < 0) {
            if (g_log) fprintf(stderr, "[rmx-vk] ION share failed: %s\n", strerror(errno));
            continue;
        }
        if (real_size) *real_size = size;
        return f.fd;
    }
    return -1;
}

static VkResult my_AllocateMemory(VkDevice dev, const VkMemoryAllocateInfo *info,
                                  const void *alloc, VkDeviceMemory *mem) {
    const VkExportMemoryAllocateInfo *exp = NULL;
    const VkMemoryDedicatedAllocateInfo *ded = NULL;
    const VkMemoryAllocateFlagsInfo *fl = NULL;
    int has_import = 0;

    for (const VkBaseInStructure *p = info->pNext; p; p = p->pNext) {
        if (p->sType == ST_EXPORT_MEM)      exp = (const VkExportMemoryAllocateInfo *)p;
        else if (p->sType == ST_IMPORT_FD)  has_import = 1;
        else if (p->sType == ST_DEDICATED)  ded = (const VkMemoryDedicatedAllocateInfo *)p;
        else if (p->sType == ST_MEM_ALLOC_FLAGS) fl = (const VkMemoryAllocateFlagsInfo *)p;
    }

    if (exp && !has_import && (exp->handleTypes & (HT_DMABUF | HT_OPAQUE_FD))) {
        int has_ded_img = (ded && ded->image != 0);
        const char *ded_mode = getenv("RMX_EXPORT_DED");
        int use_native_ded = has_ded_img && ded_mode && !strcmp(ded_mode, "native");

        if (g_log)
            fprintf(stderr, "[rmx-vk] AllocMem EXPORT size=%llu type=%u ded_img=%d htypes=0x%x\n",
                    (unsigned long long)info->allocationSize, info->memoryTypeIndex,
                    has_ded_img, exp->handleTypes);

        if (use_native_ded)
            return g_next_alloc_mem(dev, info, alloc, mem);

        uint64_t real = 0;
        int fd = ion_alloc_dmabuf(info->allocationSize, &real);
        if (fd < 0) {
            if (g_log) fprintf(stderr, "[rmx-vk] ion_alloc_dmabuf(%llu) failed\n",
                               (unsigned long long)info->allocationSize);
            return -1000072003;
        }

        /* Build a clean stack-local pNext chain (thread-safe, never mutates caller structs). */
        VkImportMemoryFdInfoKHR imp = { ST_IMPORT_FD, NULL, HT_DMABUF, fd };
        VkMemoryDedicatedAllocateInfo ded_copy;
        VkMemoryAllocateFlagsInfo fl_copy;
        const void *head = &imp;
        if (ded) {
            ded_copy = *ded;
            ded_copy.pNext = head;
            head = &ded_copy;
        }
        if (fl) {
            fl_copy = *fl;
            fl_copy.pNext = head;
            head = &fl_copy;
        }
        VkMemoryAllocateInfo mod = *info;
        mod.pNext = head;

        VkResult r = g_next_alloc_mem(dev, &mod, alloc, mem);
        if (r != 0) {
            close(fd);
            if (g_log) fprintf(stderr, "[rmx-vk]   ION import FAILED r=%d\n", r);
        } else if (g_log) {
            fprintf(stderr, "[rmx-vk]   ION import OK (%llu bytes) mem=0x%llx\n",
                    (unsigned long long)real, (unsigned long long)*mem);
        }
        return r;
    }

    /*
     * Import path.  Mesa/zink hands us a chain that carries BOTH
     * VkImportMemoryFdInfoKHR and VkExportMemoryAllocateInfo when the
     * buffer is a dma-buf that will be re-exported.  malisx2 rejects that
     * combination on an ION fd with VK_ERROR_INVALID_EXTERNAL_HANDLE
     * (-1000072003), which is exactly what wlroots' eglCreateImageKHR
     * hits when it self-imports the swapchain buffer.  Rebuild the chain
     * without the export entry; the fd import is what actually matters.
     */
    if (has_import) {
        const VkBaseInStructure *chain[8];
        int nchain = 0;
        int imp_fd = -1;
        for (const VkBaseInStructure *p = info->pNext; p && nchain < 8; p = p->pNext) {
            if (p->sType == ST_IMPORT_FD)
                imp_fd = ((const VkImportMemoryFdInfoKHR *)p)->fd;
            /* malisx2 rejects export+import on the same ION fd; drop export */
            if (p->sType == ST_EXPORT_MEM)
                continue;
            chain[nchain++] = p;
        }
        VkResult r = 0;
        /*
         * Re-link the retained nodes in a stack-local copy.  VkBaseInStructure
         * is only {sType, pNext}; the concrete structs are larger
         * (VkImportMemoryFdInfoKHR is 32 bytes), so each node gets its own
         * 128-byte cell and is memcpy'd in full before pNext is rewritten.
         */
        enum { RMX_NODE_MAX = 8, RMX_NODE_BYTES = 128 };
        unsigned char node_store[RMX_NODE_MAX][RMX_NODE_BYTES];
        const void *relinked[RMX_NODE_MAX];
        for (int i = 0; i < nchain; i++) {
            memset(node_store[i], 0, RMX_NODE_BYTES);
            memcpy(node_store[i], chain[i], RMX_NODE_BYTES);
            ((VkBaseInStructure *)node_store[i])->pNext = NULL;
            relinked[i] = node_store[i];
        }
        for (int i = 0; i + 1 < nchain; i++)
            ((VkBaseInStructure *)node_store[i])->pNext = relinked[i + 1];
        VkMemoryAllocateInfo mod = *info;
        mod.pNext = nchain ? relinked[0] : NULL;
        r = g_next_alloc_mem(dev, &mod, alloc, mem);
        if (r == 0 && imp_fd >= 0) {
            int dupfd = dup(imp_fd);
            if (dupfd >= 0)
                import_track(*mem, dupfd);
        }
        if (g_log) {
            char dp[64] = "?", lnk[256] = "?";
            snprintf(dp, sizeof(dp), "/proc/self/fd/%d", imp_fd);
            ssize_t n = readlink(dp, lnk, sizeof(lnk) - 1);
            if (n > 0) lnk[n] = 0;
            fprintf(stderr, "[rmx-vk] AllocMem IMPORT (export stripped) type=%u fd=%d (%s) -> r=%d\n",
                    info->memoryTypeIndex, imp_fd, lnk, r);
        }
        return r;
    }

    VkResult r = g_next_alloc_mem(dev, info, alloc, mem);
    if (g_log && (r != 0 || getenv("RMX_VK_LOG_ALL")))
        fprintf(stderr, "[rmx-vk] AllocMem PLAIN size=%llu type=%u exp=%d imp=%d -> r=%d\n",
                (unsigned long long)info->allocationSize, info->memoryTypeIndex,
                exp ? (int)exp->handleTypes : 0, has_import, r);
    return r;
}

static VkResult my_GetMemoryFdKHR(VkDevice dev, const VkMemoryGetFdInfoKHR *info, int *pFd) {
    VkMemoryGetFdInfoKHR mod = *info;
    if (mod.handleType == HT_OPAQUE_FD)
        mod.handleType = HT_DMABUF;
    VkResult r = g_next_get_mem_fd(dev, &mod, pFd);
    if (r != 0 && info->handleType == HT_DMABUF) {
        /* Imported ION memory: hand back a dup() of the original dma-buf. */
        int fd = import_lookup(info->memory);
        if (fd >= 0 && pFd) {
            int d = dup(fd);
            if (d >= 0) {
                *pFd = d;
                r = 0;
                if (g_log)
                    fprintf(stderr, "[rmx-vk] GetMemoryFdKHR mem=0x%llx -> re-export dup fd=%d\n",
                            (unsigned long long)info->memory, d);
                return r;
            }
        }
    }
    if (g_log)
        fprintf(stderr, "[rmx-vk] GetMemoryFdKHR mem=0x%llx req=0x%x -> r=%d fd=%d\n",
                (unsigned long long)info->memory, info->handleType, r, pFd ? *pFd : -1);
    return r;
}

/*
 * vkFreeMemory hook: release the dup()ed dma-buf we kept for re-export.
 * Without this every imported swapchain buffer leaks one fd and the
 * compositor eventually hits EMFILE ("Too many open files"), which shows up
 * as "ZINK: failed to dup dmabuf fd" + EGL_BAD_ALLOC.
 */
static void (*g_next_free_mem)(VkDevice, VkDeviceMemory, const void *);

static void my_FreeMemory(VkDevice dev, VkDeviceMemory mem, const void *alloc) {
    int fd = import_lookup(mem);
    if (fd >= 0) {
        close(fd);
        import_forget(mem);
    }
    if (g_next_free_mem)
        g_next_free_mem(dev, mem, alloc);
}

static VkResult my_CreateInstance(const void *ci, const void *alloc, VkInstance *inst) {
    VkLayerInstanceCreateInfo *ch = (VkLayerInstanceCreateInfo *)((const VkBaseInStructure *)ci)->pNext;
    while (ch && !(ch->sType == 47 && ch->function == 0)) ch = (VkLayerInstanceCreateInfo *)ch->pNext;
    if (!ch || !ch->u.pLayerInfo) return -3;
    PFN_vkGetInstanceProcAddr gipa = ch->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    ch->u.pLayerInfo = ch->u.pLayerInfo->pNext;
    VkResult (*next)(const void *, const void *, VkInstance *) = (void *)gipa(NULL, "vkCreateInstance");
    VkResult r = next(ci, alloc, inst);
    if (r == 0) {
        g_next_gipa = gipa;
        g_next_enum_dev_ext = (void *)gipa(*inst, "vkEnumerateDeviceExtensionProperties");
        g_log = getenv("RMX_VK_LOG") != NULL;
    }
    return r;
}

static int hidden(const char *name) {
    const char *h = getenv("RMX_HIDE_EXTS");
    if (!h) h = "VK_KHR_dynamic_rendering";
    if (!*h) return 0;
    size_t n = strlen(name);
    for (const char *p = h; (p = strstr(p, name)); p += n) {
        int start_ok = (p == h) || p[-1] == ',';
        int end_ok = p[n] == ',' || p[n] == 0;
        if (start_ok && end_ok) return 1;
    }
    return 0;
}

static VkResult my_EnumerateDeviceExtensionProperties(VkPhysicalDevice pd, const char *layer,
                                                      uint32_t *pCount, VkExtensionProperties *pProps) {
    if (layer) {
        if (!strcmp(layer, "VK_LAYER_RMX_zink_compat")) { *pCount = 0; return 0; }
        return g_next_enum_dev_ext(pd, layer, pCount, pProps);
    }
    uint32_t base = 0;
    VkResult r = g_next_enum_dev_ext(pd, NULL, &base, NULL);
    if (r) return r;
    VkExtensionProperties *tmp = calloc(base ? base : 1, sizeof(*tmp));
    r = g_next_enum_dev_ext(pd, NULL, &base, tmp);
    if (r) { free(tmp); return r; }

    VkExtensionProperties *out = calloc(base + NUM_EXTRA, sizeof(*out));
    uint32_t n = 0;
    for (uint32_t j = 0; j < base; j++)
        if (!hidden(tmp[j].extensionName)) out[n++] = tmp[j];
    for (int i = 0; i < NUM_EXTRA; i++) {
        int have = 0;
        for (uint32_t j = 0; j < n; j++)
            if (!strcmp(out[j].extensionName, EXTRA_EXTS[i])) { have = 1; break; }
        if (!have) {
            strncpy(out[n].extensionName, EXTRA_EXTS[i], 255);
            out[n].specVersion = 1;
            n++;
        }
    }
    VkResult ret = 0;
    if (!pProps) {
        *pCount = n;
    } else {
        uint32_t cap = *pCount, k = cap < n ? cap : n;
        memcpy(pProps, out, k * sizeof(*out));
        *pCount = k;
        if (k < n) ret = 5;
    }
    free(tmp);
    free(out);
    return ret;
}

static VkResult my_CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
                                const void *alloc, VkDevice *dev) {
    VkLayerDeviceCreateInfo *ch = (VkLayerDeviceCreateInfo *)ci->pNext;
    while (ch && !(ch->sType == 48 && ch->function == 0)) ch = (VkLayerDeviceCreateInfo *)ch->pNext;
    if (!ch || !ch->u.pLayerInfo) return -3;
    PFN_vkGetInstanceProcAddr gipa = ch->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr gdpa = ch->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    ch->u.pLayerInfo = ch->u.pLayerInfo->pNext;

    VkDeviceCreateInfo mod = *ci;
    const char **filt = NULL;
    if (mod.enabledExtensionCount && mod.ppEnabledExtensionNames) {
        filt = calloc(mod.enabledExtensionCount, sizeof(char *));
        uint32_t n = 0;
        for (uint32_t i = 0; i < mod.enabledExtensionCount; i++)
            if (!is_extra_ext(mod.ppEnabledExtensionNames[i]))
                filt[n++] = mod.ppEnabledExtensionNames[i];
        mod.enabledExtensionCount = n;
        mod.ppEnabledExtensionNames = filt;
    }

    VkResult (*next)(VkPhysicalDevice, const VkDeviceCreateInfo *, const void *, VkDevice *) =
        (void *)gipa(NULL, "vkCreateDevice");
    VkResult r = next(pd, &mod, alloc, dev);
    free(filt);
    if (r == 0) {
        g_next_gdpa = gdpa;
        g_next_alloc_mem = (void *)gdpa(*dev, "vkAllocateMemory");
        g_next_get_mem_fd = (void *)gdpa(*dev, "vkGetMemoryFdKHR");
        g_next_free_mem = (void *)gdpa(*dev, "vkFreeMemory");
    }
    return r;
}

__attribute__((visibility("default")))
PFN_vkVoidFunction rmx_GetDeviceProcAddr(VkDevice dev, const char *name) {
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)rmx_GetDeviceProcAddr;
    if (!strcmp(name, "vkAllocateMemory")) return (PFN_vkVoidFunction)my_AllocateMemory;
    if (!strcmp(name, "vkGetMemoryFdKHR") && g_next_get_mem_fd) return (PFN_vkVoidFunction)my_GetMemoryFdKHR;
    if (!strcmp(name, "vkFreeMemory") && g_next_free_mem) return (PFN_vkVoidFunction)my_FreeMemory;
    if (g_next_gdpa) {
        PFN_vkVoidFunction fn = g_next_gdpa(dev, name);
        if (fn) return fn;
        if (!strcmp(name, "vkCreateDescriptorUpdateTemplateKHR"))
            return g_next_gdpa(dev, "vkCreateDescriptorUpdateTemplate");
        if (!strcmp(name, "vkDestroyDescriptorUpdateTemplateKHR"))
            return g_next_gdpa(dev, "vkDestroyDescriptorUpdateTemplate");
        if (!strcmp(name, "vkUpdateDescriptorSetWithTemplateKHR"))
            return g_next_gdpa(dev, "vkUpdateDescriptorSetWithTemplate");
    }
    return NULL;
}

__attribute__((visibility("default")))
PFN_vkVoidFunction rmx_GetInstanceProcAddr(VkInstance inst, const char *name) {
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)rmx_GetInstanceProcAddr;
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)rmx_GetDeviceProcAddr;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)my_CreateInstance;
    if (!strcmp(name, "vkCreateDevice")) return (PFN_vkVoidFunction)my_CreateDevice;
    if (!strcmp(name, "vkEnumerateDeviceExtensionProperties"))
        return (PFN_vkVoidFunction)my_EnumerateDeviceExtensionProperties;
    if (!strcmp(name, "vkGetPhysicalDeviceProperties2") ||
        !strcmp(name, "vkGetPhysicalDeviceProperties2KHR")) {
        if (!g_next_gpd_props2 && g_next_gipa) {
            PFN_vkVoidFunction n = g_next_gipa(inst, "vkGetPhysicalDeviceProperties2");
            if (!n)
                n = g_next_gipa(inst, "vkGetPhysicalDeviceProperties2KHR");
            g_next_gpd_props2 = (void *)n;
        }
        return (PFN_vkVoidFunction)my_GetPhysicalDeviceProperties2;
    }
    if (g_next_gipa) return g_next_gipa(inst, name);
    return NULL;
}
