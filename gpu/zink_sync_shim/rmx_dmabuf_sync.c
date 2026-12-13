/* rmx_dmabuf_sync - userspace shim for the MTK 4.14 dma-buf sync-file gap.
 *
 * Why this exists
 * ---------------
 * Mesa 25.0.7 zink (src/gallium/drivers/zink/zink_screen.c,
 * zink_screen_export_dmabuf_semaphore()) obtains a dma-buf fd through
 * vkGetMemoryFdKHR() and then calls
 *     drmIoctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &export)
 * before closing that fd on its success path.  On the MTK 4.14 kernel used by
 * the RMX2111 the generic dma-buf sync-file ioctl is not implemented, so the
 * ioctl returns ENOTTY.  Mesa 25.0.7 returns early from that error path WITHOUT
 * close(fd) - a bug fixed upstream by adding close(fd) right after drmIoctl.
 * Every frame that needs a foreign-queue import therefore leaks one dma-buf
 * fd inside the compositor, which is exactly the 53 -> 1020 fd growth.
 *
 * What this shim does
 * -------------------
 * It wraps drmIoctl().  Only when the target fd really is a dma-buf
 * (st_dev:st_ino matches the anon dma-buf inode, cross-checked through
 * /proc/self/fd) AND the kernel answers ENOTTY/ENOSYS to
 * DMA_BUF_IOCTL_EXPORT_SYNC_FILE, it reports "no sync file" (export.fd = -1)
 * and returns success.  Mesa then follows its normal success path, which
 * unconditionally closes the dma-buf fd it just obtained, and the imported
 * -1 sync file fails cleanly (DestroySemaphore) - no fd leak, no behaviour
 * change for every other ioctl and every other fd type.
 *
 * The shim never closes an fd itself, so there is no risk of closing an fd
 * number that has already been reused: Mesa keeps full ownership throughout.
 *
 * Build: see build.sh.  Installed as /usr/local/lib/librmx_dmabuf_sync.so and
 * preloaded by zink-env.sh for the gles2/Mesa-zink session.
 * Disable with RMX_NO_DMABUF_SYNC_SHIM=1.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <linux/dma-buf.h>

typedef int (*drm_ioctl_fn)(int, unsigned long, void *);

static int shim_disabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("RMX_NO_DMABUF_SYNC_SHIM");
        cached = (v && *v && strcmp(v, "0")) ? 1 : 0;
    }
    return cached;
}

/* A dma-buf fd is an anon inode on the dma-buf filesystem (dev_t 0:10) and
 * readlink(/proc/self/fd/N) is the literal string "/dmabuf:".  Require both
 * so a recycled fd number on another filesystem can never match. */
static int is_dmabuf_fd(int fd)
{
    char path[64], target[128];
    ssize_t n;
    struct stat st;

    if (fd < 0)
        return 0;
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    n = readlink(path, target, sizeof(target) - 1);
    if (n <= 0)
        return 0;
    target[n] = '\0';
    if (strncmp(target, "/dmabuf:", 8))
        return 0;
    if (fstat(fd, &st))
        return 0;
    return major(st.st_dev) == 0 && minor(st.st_dev) == 10;
}

static int real_drm_ioctl(int fd, unsigned long request, void *arg)
{
    static drm_ioctl_fn fn;
    if (!fn)
        fn = (drm_ioctl_fn)dlsym(RTLD_NEXT, "drmIoctl");
    if (!fn) {
        errno = ENOSYS;
        return -1;
    }
    return fn(fd, request, arg);
}

static int emulate_missing_sync_file(int fd, unsigned long request, void *arg, int saved_errno)
{
    struct dma_buf_export_sync_file *e = arg;

    if (shim_disabled())
        return 0;
    if (request != (unsigned long)DMA_BUF_IOCTL_EXPORT_SYNC_FILE || !arg)
        return 0;
    if (saved_errno != ENOTTY && saved_errno != ENOSYS && saved_errno != EBADF)
        return 0;
    if (!is_dmabuf_fd(fd))
        return 0;

    e->fd = -1;
    if (getenv("RMX_VK_LOG"))
        fprintf(stderr, "[rmx-vk] dmabuf sync shim: EXPORT_SYNC_FILE unsupported (errno %d), "
                        "reporting no sync file for fd %d\n", saved_errno, fd);
    errno = 0;
    return 1;
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
    int r = real_drm_ioctl(fd, request, arg);
    if (r == 0)
        return 0;
    {
        int saved = errno;
        if (emulate_missing_sync_file(fd, request, arg, saved))
            return 0;
        errno = saved;
    }
    return r;
}

int ioctl(int fd, unsigned long request, ...)
{
    static int (*real)(int, unsigned long, void *);
    va_list ap;
    void *arg;
    int r;

    if (!real)
        real = (int (*)(int, unsigned long, void *))dlsym(RTLD_NEXT, "ioctl");
    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (!real) {
        errno = ENOSYS;
        return -1;
    }
    r = real(fd, request, arg);
    if (r == 0)
        return 0;
    {
        int saved = errno;
        if (emulate_missing_sync_file(fd, request, arg, saved))
            return 0;
        errno = saved;
    }
    return r;
}
