/* ion_vk.c - Headless Vulkan zero-copy dma-buf round-trip through rmx_zink_layer.
 * 1. allocate exportable (DMA_BUF) device memory -> layer turns it into MTK /dev/ion
 * 2. vkGetMemoryFdKHR(DMA_BUF) -> fd
 * 3. import same fd as a second VkDeviceMemory
 * 4. bind two buffers, write via one, read via the other -> aliasing proves zero-copy
 * 5. dump ION fd path + fill patterns
 */
#define _DEFAULT_SOURCE
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#define CK(x) do { VkResult r_=(x); if(r_!=VK_SUCCESS){ fprintf(stderr,"FAIL %s -> %d\n",#x,r_); return 1; } } while(0)
#define VKCK(x) do { VkResult r_=(x); if(r_!=VK_SUCCESS){ fprintf(stderr,"FAIL %s -> %d (%s)\n",#x,r_,#x); return 1; } } while(0)

static uint32_t find_mem_type(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return ~0u;
}

int main(void)
{
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    ai.apiVersion = VK_API_VERSION_1_3;
    ai.pApplicationName = "ion_vk";
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &ai;
    VkInstance inst; CK(vkCreateInstance(&ici, NULL, &inst));

    uint32_t nd = 0; CK(vkEnumeratePhysicalDevices(inst, &nd, NULL));
    if (!nd) { fprintf(stderr, "no device\n"); return 1; }
    VkPhysicalDevice pds[8]; if (nd > 8) nd = 8; CK(vkEnumeratePhysicalDevices(inst, &nd, pds));
    VkPhysicalDevice pd = pds[0];
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    printf("device: %s  api=%u.%u.%u\n", props.deviceName,
           VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion));

    const char *dext[] = { VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                           VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME };
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueCount = 1; qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 2; dci.ppEnabledExtensionNames = dext;
    VkDevice dev; CK(vkCreateDevice(pd, &dci, NULL, &dev));

    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = 1 << 20; bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer b1, b2; CK(vkCreateBuffer(dev, &bci, NULL, &b1)); CK(vkCreateBuffer(dev, &bci, NULL, &b2));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, b1, &mr);
    printf("buffer req: size=%llu typeBits=0x%x\n", (unsigned long long)mr.size, mr.memoryTypeBits);
    uint32_t mt = find_mem_type(pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == ~0u) mt = find_mem_type(pd, mr.memoryTypeBits, 0);
    printf("memoryTypeIndex = %u\n", mt);

    VkExportMemoryAllocateInfo exp = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO };
    exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.pNext = &exp; mai.allocationSize = mr.size; mai.memoryTypeIndex = mt;
    VkDeviceMemory m1; CK(vkAllocateMemory(dev, &mai, NULL, &m1));

    PFN_vkGetMemoryFdKHR getfd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR");
    if (!getfd) { fprintf(stderr, "no vkGetMemoryFdKHR\n"); return 1; }
    VkMemoryGetFdInfoKHR gfi = { VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR };
    gfi.memory = m1; gfi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    int fd = -1; CK(getfd(dev, &gfi, &fd));
    char p[64], lnk[256] = "?"; snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(p, lnk, sizeof lnk - 1); if (n > 0) lnk[n] = 0;
    printf("export fd=%d -> %s\n", fd, lnk);

    VkImportMemoryFdInfoKHR imp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR };
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT; imp.fd = fd;
    VkMemoryAllocateInfo mai2 = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai2.pNext = &imp; mai2.allocationSize = mr.size; mai2.memoryTypeIndex = mt;
    VkDeviceMemory m2; CK(vkAllocateMemory(dev, &mai2, NULL, &m2));

    CK(vkBindBufferMemory(dev, b1, m1, 0));
    CK(vkBindBufferMemory(dev, b2, m2, 0));

    void *p1 = NULL, *p2 = NULL;
    CK(vkMapMemory(dev, m1, 0, VK_WHOLE_SIZE, 0, &p1));
    CK(vkMapMemory(dev, m2, 0, VK_WHOLE_SIZE, 0, &p2));
    memset(p1, 0x5A, 4096);
    printf("host write via m1; read via imported m2: %02x %02x %02x %02x (expect 5a 5a 5a 5a)\n",
           ((unsigned char*)p2)[0], ((unsigned char*)p2)[1], ((unsigned char*)p2)[2], ((unsigned char*)p2)[3]);
    int alias_ok = memcmp(p1, p2, 4096) == 0;
    vkUnmapMemory(dev, m1); vkUnmapMemory(dev, m2);
    printf("aliasing (zero-copy) = %s\n", alias_ok ? "YES" : "NO");
    close(fd);
    vkDestroyBuffer(dev, b1, NULL); vkDestroyBuffer(dev, b2, NULL);
    vkFreeMemory(dev, m1, NULL); vkFreeMemory(dev, m2, NULL);
    vkDestroyDevice(dev, NULL); vkDestroyInstance(inst, NULL);
    return alias_ok ? 0 : 3;
}
