/* ion_test.c - MTK 4.14 legacy ION alloc + dma-buf import/export sanity */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>

struct ion_alloc { size_t len, align; unsigned int heap_id_mask, flags; int handle; };
struct ion_fd_data { int handle, fd; };
struct ion_handle_data { int handle; };
#define ION_IOC_ALLOC _IOWR('I', 0, struct ion_alloc)
#define ION_IOC_FREE  _IOWR('I', 1, struct ion_handle_data)
#define ION_IOC_SHARE _IOWR('I', 4, struct ion_fd_data)

static int try_heap(int fd, unsigned mask, size_t len)
{
    struct ion_alloc a = { len, 4096, mask, 0, -1 };
    if (ioctl(fd, ION_IOC_ALLOC, &a) < 0) {
        printf("heap 0x%x alloc len=%zu FAIL: %s\n", mask, len, strerror(errno));
        return -1;
    }
    struct ion_fd_data f = { a.handle, -1 };
    if (ioctl(fd, ION_IOC_SHARE, &f) < 0 || f.fd < 0) {
        printf("heap 0x%x share FAIL: %s\n", mask, strerror(errno));
        struct ion_handle_data h = { a.handle };
        ioctl(fd, ION_IOC_FREE, &h);
        return -1;
    }
    struct ion_handle_data h = { a.handle };
    ioctl(fd, ION_IOC_FREE, &h);
    char path[64], lnk[256];
    snprintf(path, sizeof path, "/proc/self/fd/%d", f.fd);
    ssize_t n = readlink(path, lnk, sizeof lnk - 1);
    if (n > 0) lnk[n] = 0; else strcpy(lnk, "?");
    printf("heap 0x%x alloc len=%zu OK fd=%d -> %s\n", mask, len, f.fd, lnk);
    /* touch it to fault pages in */
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, f.fd, 0);
    if (p != MAP_FAILED) { memset(p, 0xA5, len); printf("  mmap+memset(%zu) OK\n", len); munmap(p, len); }
    else printf("  mmap FAIL: %s\n", strerror(errno));
    close(f.fd);
    return 0;
}

int main(void)
{
    int fd = open("/dev/ion", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open /dev/ion"); return 1; }
    printf("=== /dev/ion opened ===\n");
    int ok = 0;
    ok += (try_heap(fd, 1u << 10, 1024 * 1024) == 0);
    ok += (try_heap(fd, 1u << 0,  1024 * 1024) == 0);
    ok += (try_heap(fd, 1u << 10, 4096) == 0);
    printf("=== %d/3 heaps OK ===\n", ok);
    close(fd);
    return ok ? 0 : 2;
}
