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

typedef struct {
    uint32_t sType; const void *pNext; int function;
    union { VkLayerDeviceLink *pLayerInfo; void *pad[4]; } u;
} VkLayerDeviceCreateInfo;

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

static const char *EXTRA_EXTS[] = {
    "VK_KHR_imageless_framebuffer",
    "VK_KHR_descriptor_update_template",
    "VK_KHR_maintenance2",
    "VK_KHR_maintenance3",
};
#define NUM_EXTRA 4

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

    return g_next_alloc_mem(dev, info, alloc, mem);
}

static VkResult my_GetMemoryFdKHR(VkDevice dev, const VkMemoryGetFdInfoKHR *info, int *pFd) {
    VkMemoryGetFdInfoKHR mod = *info;
    if (mod.handleType == HT_OPAQUE_FD)
        mod.handleType = HT_DMABUF;
    VkResult r = g_next_get_mem_fd(dev, &mod, pFd);
    if (g_log)
        fprintf(stderr, "[rmx-vk] GetMemoryFdKHR mem=0x%llx req=0x%x -> r=%d fd=%d\n",
                (unsigned long long)info->memory, info->handleType, r, pFd ? *pFd : -1);
    return r;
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
    }
    return r;
}

__attribute__((visibility("default")))
PFN_vkVoidFunction rmx_GetDeviceProcAddr(VkDevice dev, const char *name) {
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)rmx_GetDeviceProcAddr;
    if (!strcmp(name, "vkAllocateMemory")) return (PFN_vkVoidFunction)my_AllocateMemory;
    if (!strcmp(name, "vkGetMemoryFdKHR") && g_next_get_mem_fd) return (PFN_vkVoidFunction)my_GetMemoryFdKHR;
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
    if (g_next_gipa) return g_next_gipa(inst, name);
    return NULL;
}
