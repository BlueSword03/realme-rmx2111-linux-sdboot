/*
 * rmx_v4l2_ion.c - LD_PRELOAD V4L2 MMAP -> MTK ION DMABUF bridge & MM21 detiler
 *                  for RMX2111 (MT6853 Linux 4.14.186 + vpud).
 *
 * Bridges standard Linux V4L2 M2M clients (FFmpeg, mpv, GStreamer) onto MTK's
 * Android 4.14 mtk-vcodec-dec (/dev/video1) & mtk-vcodec-enc (/dev/video2):
 *   1. Translates V4L2_MEMORY_MMAP REQBUFS/QUERYBUF/QBUF/DQBUF/mmap into /dev/ion
 *      V4L2_MEMORY_DMABUF buffers (MTK multimedia heap 1<<10) so vpud's ION
 *      importer receives valid dma-buf fds via get_mapped_fd().
 *   2. Sets buf->reserved = 0xFFFFFFFF on decoder CAPTURE_MPLANE QBUF so
 *      mtk_vcodec_dec.c sets general_user_fd = -1 instead of 0 (stdin).
 *   3. Works around MTK kernel bug in mtk_vcodec_dec.c:1541 where G_SELECTION
 *      (COMPOSE/CROP) shifts the crop rect by 4 bytes (uses COMPOSE_DEFAULT).
 *   4. Translates MTK 'H265' fourcc <-> standard Linux 'HEVC' fourcc for both
 *      decoder and encoder.
 *   5. Filters decoder CAPTURE_MPLANE to standard NV12/YV12 and maps M21S/MM21
 *      16x32 block-tiled frames to linear NV12 into a separate CPU-cached shadow
 *      buffer on DQBUF (keeping hardware DPB reference frames in ION untouched!).
 *   6. Suppresses spurious POLLERR on uninitialized decoder CAPTURE queues so
 *      FFmpeg 5.1's v4l2_dequeue_v4l2buf() (used by mpv) doesn't NULL-deref
 *      capture->buffers when polling with timeout=0 before the first packet.
 *
 * Zero kernel modifications required.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef V4L2_PIX_FMT_HEVC
#define V4L2_PIX_FMT_HEVC v4l2_fourcc('H', 'E', 'V', 'C')
#endif
#define MTK_PIX_FMT_H265  v4l2_fourcc('H', '2', '6', '5')
#define MTK_PIX_FMT_M21S  v4l2_fourcc('M', '2', '1', 'S')
#define MTK_PIX_FMT_MM21  v4l2_fourcc('M', 'M', '2', '1')

/* MTK 4.14 legacy ION ioctls */
struct rmx_ion_alloc {
    size_t len;
    size_t align;
    unsigned int heap_id_mask;
    unsigned int flags;
    int handle;
};
struct rmx_ion_fd_data {
    int handle;
    int fd;
};
struct rmx_ion_handle_data {
    int handle;
};
#define RMX_ION_IOC_ALLOC _IOWR('I', 0, struct rmx_ion_alloc)
#define RMX_ION_IOC_FREE  _IOWR('I', 1, struct rmx_ion_handle_data)
#define RMX_ION_IOC_SHARE _IOWR('I', 4, struct rmx_ion_fd_data)
#define RMX_ION_MM_HEAP_MASK (1u << 10)
#define RMX_ION_FLAG_CACHED  1u

struct rmx_dma_buf_sync { uint64_t flags; };
#define RMX_DMA_BUF_SYNC_READ  (1ULL << 0)
#define RMX_DMA_BUF_SYNC_START (0ULL << 2)
#define RMX_DMA_BUF_SYNC_END   (1ULL << 2)
#define RMX_DMA_BUF_IOCTL_SYNC _IOW('b', 0, struct rmx_dma_buf_sync)

#define MAX_TRACKED_FDS 64
#define MAX_BUFS 32
#define MAX_PLANES 4
#define FAKE_OFF_TAG 0x70000000U

struct queue_state {
    int shimmed; /* 1 if client requested MMAP and we bridged to DMABUF */
    int use_shadow; /* 1 for decoder CAPTURE_MPLANE (preserves HW DPB + CPU cache) */
    unsigned int count;
    unsigned int num_planes;
    uint32_t width;
    uint32_t height;
    int ion_fd[MAX_BUFS][MAX_PLANES];
    uint32_t ion_len[MAX_BUFS][MAX_PLANES];
    uint8_t *ion_map[MAX_BUFS][MAX_PLANES];
    uint8_t *shadow_map[MAX_BUFS][MAX_PLANES];
};

struct v4l2_fd_state {
    int in_use;
    int fd;
    int is_dec; /* 1 = mtk-vcodec-dec, 0 = mtk-vcodec-enc */
    uint32_t hw_cap_fourcc;
    struct queue_state q[2]; /* 0 = OUTPUT_MPLANE, 1 = CAPTURE_MPLANE */
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct v4l2_fd_state g_fds[MAX_TRACKED_FDS];
static int g_ion_dev = -1;
static int g_debug = -1;

static int (*real_ioctl)(int, unsigned long, ...) = NULL;
static void *(*real_mmap)(void *, size_t, int, int, int, off_t) = NULL;
static void *(*real_mmap64)(void *, size_t, int, int, int, off64_t) = NULL;
static int (*real_munmap)(void *, size_t) = NULL;
static int (*real_close)(int) = NULL;
static int (*real_poll)(struct pollfd *, nfds_t, int) = NULL;
static int (*real_ppoll)(struct pollfd *, nfds_t, const struct timespec *, const sigset_t *) = NULL;

static void init_syms(void) {
    if (!real_ioctl)  real_ioctl  = dlsym(RTLD_NEXT, "ioctl");
    if (!real_mmap)   real_mmap   = dlsym(RTLD_NEXT, "mmap");
    if (!real_mmap64) real_mmap64 = dlsym(RTLD_NEXT, "mmap64");
    if (!real_munmap) real_munmap = dlsym(RTLD_NEXT, "munmap");
    if (!real_close)  real_close  = dlsym(RTLD_NEXT, "close");
    if (!real_poll)   real_poll   = dlsym(RTLD_NEXT, "poll");
    if (!real_ppoll)  real_ppoll  = dlsym(RTLD_NEXT, "ppoll");
    if (g_debug < 0) {
        const char *e = getenv("RMX_V4L2_DEBUG");
        g_debug = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
    }
}

#define DBG(fmt, ...) do { if (g_debug > 0) fprintf(stderr, "[rmx_v4l2_ion] " fmt "\n", ##__VA_ARGS__); } while (0)

static int qtype_to_idx(uint32_t type) {
    if (type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE)  return 0;
    if (type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) return 1;
    return -1;
}

static uint32_t make_fake_offset(int q_idx, unsigned int buf_idx, unsigned int plane_idx) {
    return FAKE_OFF_TAG
         | (((uint32_t)q_idx & 1U) << 20)
         | ((buf_idx & 0x3FU) << 14)
         | ((plane_idx & 0x3U) << 12);
}

static int parse_fake_offset(uint64_t off, int *q_idx, unsigned int *buf_idx, unsigned int *plane_idx) {
    if ((off & 0xFF000000ULL) != FAKE_OFF_TAG) return 0;
    *q_idx     = (int)((off >> 20) & 1U);
    *buf_idx   = (unsigned int)((off >> 14) & 0x3FU);
    *plane_idx = (unsigned int)((off >> 12) & 0x3U);
    return 1;
}

/* Fast 16x32 block-tiled (MTK M21S / MM21) -> linear NV12 detiler.
 * Uses 16-byte aligned copies (auto-vectorized to ARM64 LDP/STP/NEON Q-regs). */
static void detile_m21s_to_nv12(const uint8_t *restrict src, uint8_t *restrict dst,
                                uint32_t w, uint32_t h, size_t max_bytes) {
    const uint32_t y_bytes = w * h;
    const uint32_t uv_h = h / 2;
    const uint32_t uv_bytes = w * uv_h;
    if (w == 0 || h == 0 || (w & 15U) != 0 || (size_t)(y_bytes + uv_bytes) > max_bytes) {
        size_t cp = (size_t)(y_bytes + uv_bytes);
        if (cp > max_bytes) cp = max_bytes;
        memcpy(dst, src, cp);
        return;
    }

    const uint32_t tiles_x = w >> 4; /* w / 16 */
    /* Y plane: 16x32 tiles */
    const uint32_t y_tiles_y = (h + 31U) >> 5;
    for (uint32_t ty = 0; ty < y_tiles_y; ty++) {
        uint32_t y0 = ty << 5;
        uint32_t rows = (y0 + 32U <= h) ? 32U : (h - y0);
        const uint8_t *trow = src + ((size_t)ty * tiles_x * 512U);
        uint8_t *drow = dst + ((size_t)y0 * w);
        for (uint32_t tx = 0; tx < tiles_x; tx++) {
            const uint8_t *tsrc = trow + ((size_t)tx << 9); /* tx * 512 */
            uint8_t *ddst = drow + ((size_t)tx << 4);        /* tx * 16 */
            for (uint32_t r = 0; r < rows; r++) {
                memcpy(ddst + (size_t)r * w, tsrc + (size_t)r * 16U, 16U);
            }
        }
    }

    /* UV plane (interleaved): 16x16 tiles */
    const uint8_t *src_uv = src + y_bytes;
    uint8_t *dst_uv = dst + y_bytes;
    const uint32_t uv_tiles_y = (uv_h + 15U) >> 4;
    for (uint32_t ty = 0; ty < uv_tiles_y; ty++) {
        uint32_t y0 = ty << 4;
        uint32_t rows = (y0 + 16U <= uv_h) ? 16U : (uv_h - y0);
        const uint8_t *trow = src_uv + ((size_t)ty * tiles_x * 256U);
        uint8_t *drow = dst_uv + ((size_t)y0 * w);
        for (uint32_t tx = 0; tx < tiles_x; tx++) {
            const uint8_t *tsrc = trow + ((size_t)tx << 8); /* tx * 256 */
            uint8_t *ddst = drow + ((size_t)tx << 4);        /* tx * 16 */
            for (uint32_t r = 0; r < rows; r++) {
                memcpy(ddst + (size_t)r * w, tsrc + (size_t)r * 16U, 16U);
            }
        }
    }
}

static int alloc_ion_dmabuf(size_t size, unsigned int ion_flags) {
    if (g_ion_dev < 0) {
        g_ion_dev = open("/dev/ion", O_RDWR | O_CLOEXEC);
        if (g_ion_dev < 0) return -1;
    }
    if (size < 65536) size = 65536;
    size = (size + 4095U) & ~4095U;

    struct rmx_ion_alloc a;
    memset(&a, 0, sizeof(a));
    a.len = size;
    a.align = 4096;
    a.heap_id_mask = RMX_ION_MM_HEAP_MASK;
    a.flags = ion_flags;
    if (real_ioctl(g_ion_dev, RMX_ION_IOC_ALLOC, &a) < 0) {
        a.heap_id_mask = 1u << 0;
        if (real_ioctl(g_ion_dev, RMX_ION_IOC_ALLOC, &a) < 0)
            return -1;
    }
    struct rmx_ion_fd_data f = { a.handle, -1 };
    int rc = real_ioctl(g_ion_dev, RMX_ION_IOC_SHARE, &f);
    struct rmx_ion_handle_data h = { a.handle };
    real_ioctl(g_ion_dev, RMX_ION_IOC_FREE, &h);
    if (rc < 0 || f.fd < 0) return -1;
    fcntl(f.fd, F_SETFD, FD_CLOEXEC);
    return f.fd;
}

static void free_queue_locked(struct queue_state *qs) {
    for (unsigned int b = 0; b < MAX_BUFS; b++) {
        for (unsigned int p = 0; p < MAX_PLANES; p++) {
            if (qs->ion_map[b][p]) {
                real_munmap(qs->ion_map[b][p], qs->ion_len[b][p]);
                qs->ion_map[b][p] = NULL;
            }
            /* Note: shadow_map is owned/munmapped by caller (FFmpeg) */
            qs->shadow_map[b][p] = NULL;
            if (qs->ion_fd[b][p] >= 0) {
                real_close(qs->ion_fd[b][p]);
                qs->ion_fd[b][p] = -1;
                qs->ion_len[b][p] = 0;
            }
        }
    }
    qs->count = 0;
    qs->num_planes = 0;
    qs->shimmed = 0;
    qs->use_shadow = 0;
}

static struct v4l2_fd_state *find_fd_locked(int fd) {
    for (int i = 0; i < MAX_TRACKED_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].fd == fd)
            return &g_fds[i];
    }
    return NULL;
}

static struct v4l2_fd_state *register_fd_locked(int fd, int is_dec) {
    struct v4l2_fd_state *st = find_fd_locked(fd);
    if (st) {
        st->is_dec = is_dec;
        return st;
    }
    for (int i = 0; i < MAX_TRACKED_FDS; i++) {
        if (!g_fds[i].in_use) {
            st = &g_fds[i];
            memset(st, 0, sizeof(*st));
            st->in_use = 1;
            st->fd = fd;
            st->is_dec = is_dec;
            for (int qi = 0; qi < 2; qi++)
                for (int b = 0; b < MAX_BUFS; b++)
                    for (int p = 0; p < MAX_PLANES; p++)
                        st->q[qi].ion_fd[b][p] = -1;
            return st;
        }
    }
    return NULL;
}

static int is_std_dec_capture_fmt(uint32_t pixfmt) {
    return pixfmt == V4L2_PIX_FMT_NV12 || pixfmt == V4L2_PIX_FMT_YVU420;
}

static int is_mtk_block_fmt(uint32_t f) {
    char c0 = (char)(f & 0xFF), c1 = (char)((f >> 8) & 0xFF);
    return (c0 == 'M' && (c1 == '2' || c1 == 'M' || c1 == 'T' || c1 == 'C' || c1 == 'A' || c1 == 'J'))
        || (c0 == 'J' && c1 == 'C');
}

static int handle_enum_fmt_dec_cap(int fd, struct v4l2_fmtdesc *out) {
    uint32_t target_idx = out->index;
    uint32_t matched = 0;
    for (uint32_t real_idx = 0; real_idx < 64; real_idx++) {
        struct v4l2_fmtdesc probe;
        memset(&probe, 0, sizeof(probe));
        probe.index = real_idx;
        probe.type = out->type;
        if (real_ioctl(fd, VIDIOC_ENUM_FMT, &probe) < 0)
            break;
        if (is_std_dec_capture_fmt(probe.pixelformat)) {
            if (matched == target_idx) {
                *out = probe;
                out->index = target_idx;
                return 0;
            }
            matched++;
        }
    }
    errno = EINVAL;
    return -1;
}

int ioctl(int fd, unsigned long request, ...) {
    init_syms();
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);

    if (request == VIDIOC_QUERYCAP && arg) {
        int rc = real_ioctl(fd, request, arg);
        if (rc == 0) {
            struct v4l2_capability *cap = (struct v4l2_capability *)arg;
            int is_dec = -1;
            if (strcmp((const char *)cap->driver, "mtk-vcodec-dec") == 0) is_dec = 1;
            else if (strcmp((const char *)cap->driver, "mtk-vcodec-enc") == 0) is_dec = 0;
            if (is_dec >= 0) {
                pthread_mutex_lock(&g_lock);
                register_fd_locked(fd, is_dec);
                pthread_mutex_unlock(&g_lock);
                DBG("tracked fd=%d driver=%s", fd, cap->driver);
            }
        }
        return rc;
    }

    pthread_mutex_lock(&g_lock);
    struct v4l2_fd_state *st = find_fd_locked(fd);
    int is_tracked = (st != NULL);
    int is_dec = st ? st->is_dec : 0;
    pthread_mutex_unlock(&g_lock);

    if (!is_tracked || !arg) {
        return real_ioctl(fd, request, arg);
    }

    /* 1. VIDIOC_ENUM_FMT: filter decoder capture to NV12/YV12 + map H265 -> HEVC */
    if (request == VIDIOC_ENUM_FMT) {
        struct v4l2_fmtdesc *f = (struct v4l2_fmtdesc *)arg;
        if (is_dec && f->type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
            return handle_enum_fmt_dec_cap(fd, f);
        }
        int rc = real_ioctl(fd, request, arg);
        if (rc == 0 && f->pixelformat == MTK_PIX_FMT_H265) {
            f->pixelformat = V4L2_PIX_FMT_HEVC;
        }
        return rc;
    }

    /* 1b. Work around MTK kernel bug in mtk_vcodec_dec.c:1541 (4-byte shift in G_SELECTION) */
    if (request == VIDIOC_G_SELECTION && is_dec) {
        struct v4l2_selection *s = (struct v4l2_selection *)arg;
        uint32_t orig_tgt = s->target;
        if (s->target == V4L2_SEL_TGT_COMPOSE || s->target == V4L2_SEL_TGT_CROP) {
            s->target = V4L2_SEL_TGT_COMPOSE_DEFAULT;
        }
        int rc = real_ioctl(fd, VIDIOC_G_SELECTION, s);
        s->target = orig_tgt;
        DBG("G_SELECTION fd=%d rc=%d rect=%d,%d %ux%u", fd, rc, s->r.left, s->r.top, s->r.width, s->r.height);
        return rc;
    }

    /* 1c. VIDIOC_ENUM_FRAMESIZES: map HEVC -> H265 */
    if (request == VIDIOC_ENUM_FRAMESIZES) {
        struct v4l2_frmsizeenum *fs = (struct v4l2_frmsizeenum *)arg;
        int mapped = 0;
        if (fs->pixel_format == V4L2_PIX_FMT_HEVC) {
            fs->pixel_format = MTK_PIX_FMT_H265;
            mapped = 1;
        }
        int rc = real_ioctl(fd, request, fs);
        if (mapped) fs->pixel_format = V4L2_PIX_FMT_HEVC;
        return rc;
    }

    /* 1d. G_FMT / S_FMT / TRY_FMT: map HEVC <-> H265 and normalize decoder CAPTURE to NV12 */
    if (request == VIDIOC_G_FMT || request == VIDIOC_S_FMT || request == VIDIOC_TRY_FMT) {
        struct v4l2_format *f = (struct v4l2_format *)arg;
        int mapped_hevc = 0;
        if ((request == VIDIOC_S_FMT || request == VIDIOC_TRY_FMT) &&
            f->fmt.pix_mp.pixelformat == V4L2_PIX_FMT_HEVC) {
            f->fmt.pix_mp.pixelformat = MTK_PIX_FMT_H265;
            mapped_hevc = 1;
        }
        if (is_dec && f->type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE &&
            request == VIDIOC_S_FMT && f->fmt.pix_mp.pixelformat == V4L2_PIX_FMT_YUV420) {
            f->fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
        }
        int rc = real_ioctl(fd, request, f);
        if (rc == 0) {
            if (f->fmt.pix_mp.pixelformat == MTK_PIX_FMT_H265 || mapped_hevc) {
                if (f->fmt.pix_mp.pixelformat == MTK_PIX_FMT_H265)
                    f->fmt.pix_mp.pixelformat = V4L2_PIX_FMT_HEVC;
            }
            if (is_dec && f->type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
                uint32_t hw = f->fmt.pix_mp.pixelformat;
                pthread_mutex_lock(&g_lock);
                st = find_fd_locked(fd);
                if (st) {
                    st->hw_cap_fourcc = hw;
                    st->q[1].width = f->fmt.pix_mp.width;
                    st->q[1].height = f->fmt.pix_mp.height;
                }
                pthread_mutex_unlock(&g_lock);
                if (is_mtk_block_fmt(hw)) {
                    DBG("FMT req=0x%lx hw=%c%c%c%c -> NV12 (%ux%u bpl=%u sz=%u)",
                        request, hw & 255, (hw >> 8) & 255, (hw >> 16) & 255, (hw >> 24) & 255,
                        f->fmt.pix_mp.width, f->fmt.pix_mp.height,
                        f->fmt.pix_mp.plane_fmt[0].bytesperline, f->fmt.pix_mp.plane_fmt[0].sizeimage);
                    f->fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
                }
            }
        }
        return rc;
    }

    /* 2. REQBUFS: bridge MMAP -> ION DMABUF */
    if (request == VIDIOC_REQBUFS) {
        struct v4l2_requestbuffers *rb = (struct v4l2_requestbuffers *)arg;
        int qi = qtype_to_idx(rb->type);
        if (qi < 0 || rb->memory != V4L2_MEMORY_MMAP) {
            return real_ioctl(fd, request, arg);
        }

        pthread_mutex_lock(&g_lock);
        st = find_fd_locked(fd);
        if (st) free_queue_locked(&st->q[qi]);
        pthread_mutex_unlock(&g_lock);

        rb->memory = V4L2_MEMORY_DMABUF;
        int rc = real_ioctl(fd, VIDIOC_REQBUFS, rb);
        rb->memory = V4L2_MEMORY_MMAP;
        if (rc < 0 || rb->count == 0) {
            DBG("REQBUFS fd=%d q=%d count=%u rc=%d errno=%d", fd, qi, rb->count, rc, errno);
            return rc;
        }

        struct v4l2_format fmt;
        memset(&fmt, 0, sizeof(fmt));
        fmt.type = rb->type;
        if (real_ioctl(fd, VIDIOC_G_FMT, &fmt) < 0) {
            return -1;
        }
        unsigned int nplanes = fmt.fmt.pix_mp.num_planes;
        if (nplanes == 0) nplanes = 1;
        if (nplanes > MAX_PLANES) nplanes = MAX_PLANES;

        unsigned int cnt = rb->count;
        if (cnt > MAX_BUFS) cnt = MAX_BUFS;

        pthread_mutex_lock(&g_lock);
        st = find_fd_locked(fd);
        if (!st) {
            pthread_mutex_unlock(&g_lock);
            errno = EBADF;
            return -1;
        }
        struct queue_state *qs = &st->q[qi];
        qs->shimmed = 1;
        qs->use_shadow = (is_dec && qi == 1) ? 1 : 0;
        qs->count = cnt;
        qs->num_planes = nplanes;
        qs->width = fmt.fmt.pix_mp.width;
        qs->height = fmt.fmt.pix_mp.height;
        if (is_dec && qi == 1) {
            st->hw_cap_fourcc = fmt.fmt.pix_mp.pixelformat;
        }
        for (unsigned int b = 0; b < cnt; b++) {
            for (unsigned int p = 0; p < nplanes; p++) {
                uint32_t sz = fmt.fmt.pix_mp.plane_fmt[p].sizeimage;
                if (sz < 65536) sz = 1024 * 1024;
                sz = (sz + 4095U) & ~4095U;
                int ifd = alloc_ion_dmabuf(sz, qs->use_shadow ? RMX_ION_FLAG_CACHED : 0U);
                if (ifd < 0) {
                    free_queue_locked(qs);
                    pthread_mutex_unlock(&g_lock);
                    errno = ENOMEM;
                    return -1;
                }
                qs->ion_fd[b][p] = ifd;
                qs->ion_len[b][p] = sz;
                if (qs->use_shadow) {
                    void *im = real_mmap(NULL, sz, PROT_READ, MAP_SHARED, ifd, 0);
                    if (im != MAP_FAILED) qs->ion_map[b][p] = (uint8_t *)im;
                }
            }
        }
        pthread_mutex_unlock(&g_lock);
        DBG("REQBUFS fd=%d q=%d bridged %u bufs x %u planes (%ux%u sz0=%u shadow=%d)",
            fd, qi, cnt, nplanes, qs->width, qs->height, fmt.fmt.pix_mp.plane_fmt[0].sizeimage, qs->use_shadow);
        return 0;
    }

    /* 3. QUERYBUF */
    if (request == VIDIOC_QUERYBUF) {
        struct v4l2_buffer *b = (struct v4l2_buffer *)arg;
        int qi = qtype_to_idx(b->type);
        if (qi < 0 || b->memory != V4L2_MEMORY_MMAP)
            return real_ioctl(fd, request, arg);

        pthread_mutex_lock(&g_lock);
        st = find_fd_locked(fd);
        int shimmed = (st && st->q[qi].shimmed && b->index < st->q[qi].count);
        pthread_mutex_unlock(&g_lock);
        if (!shimmed) return real_ioctl(fd, request, arg);

        b->memory = V4L2_MEMORY_DMABUF;
        int rc = real_ioctl(fd, VIDIOC_QUERYBUF, b);
        b->memory = V4L2_MEMORY_MMAP;
        if (rc == 0 && b->m.planes) {
            pthread_mutex_lock(&g_lock);
            st = find_fd_locked(fd);
            if (st) {
                unsigned int np = b->length;
                if (np > st->q[qi].num_planes) np = st->q[qi].num_planes;
                for (unsigned int p = 0; p < np; p++) {
                    b->m.planes[p].m.mem_offset = make_fake_offset(qi, b->index, p);
                    if (b->m.planes[p].length == 0)
                        b->m.planes[p].length = st->q[qi].ion_len[b->index][p];
                }
            }
            pthread_mutex_unlock(&g_lock);
        }
        return rc;
    }

    /* 4. QBUF */
    if (request == VIDIOC_QBUF) {
        struct v4l2_buffer *b = (struct v4l2_buffer *)arg;
        int qi = qtype_to_idx(b->type);
        if (qi < 0 || b->memory != V4L2_MEMORY_MMAP)
            return real_ioctl(fd, request, arg);

        int fds_local[MAX_PLANES];
        uint32_t lens_local[MAX_PLANES];
        unsigned int np = 0;

        pthread_mutex_lock(&g_lock);
        st = find_fd_locked(fd);
        if (st && st->q[qi].shimmed && b->index < st->q[qi].count) {
            np = b->length;
            if (np > st->q[qi].num_planes) np = st->q[qi].num_planes;
            for (unsigned int p = 0; p < np; p++) {
                fds_local[p] = st->q[qi].ion_fd[b->index][p];
                lens_local[p] = st->q[qi].ion_len[b->index][p];
            }
        }
        pthread_mutex_unlock(&g_lock);
        if (np == 0 || !b->m.planes)
            return real_ioctl(fd, request, arg);

        uint32_t orig_off[MAX_PLANES];
        uint32_t orig_res = b->reserved;
        b->memory = V4L2_MEMORY_DMABUF;
        for (unsigned int p = 0; p < np; p++) {
            orig_off[p] = b->m.planes[p].m.mem_offset;
            b->m.planes[p].m.fd = fds_local[p];
            b->m.planes[p].length = lens_local[p];
        }
        if (is_dec && qi == 1) {
            b->reserved = 0xFFFFFFFFU;
        }
        int rc = real_ioctl(fd, VIDIOC_QBUF, b);
        b->memory = V4L2_MEMORY_MMAP;
        b->reserved = orig_res;
        for (unsigned int p = 0; p < np; p++) {
            b->m.planes[p].m.mem_offset = orig_off[p];
        }
        return rc;
    }

    /* 5. DQBUF: detile M21S/MM21 ION frame -> cached shadow NV12 buffer */
    if (request == VIDIOC_DQBUF) {
        struct v4l2_buffer *b = (struct v4l2_buffer *)arg;
        int qi = qtype_to_idx(b->type);
        if (qi < 0 || b->memory != V4L2_MEMORY_MMAP)
            return real_ioctl(fd, request, arg);

        pthread_mutex_lock(&g_lock);
        st = find_fd_locked(fd);
        int shimmed = (st && st->q[qi].shimmed);
        pthread_mutex_unlock(&g_lock);
        if (!shimmed) return real_ioctl(fd, request, arg);

        b->memory = V4L2_MEMORY_DMABUF;
        int rc = real_ioctl(fd, VIDIOC_DQBUF, b);
        b->memory = V4L2_MEMORY_MMAP;
        if (rc == 0 && b->m.planes) {
            for (unsigned int p = 0; p < b->length && p < MAX_PLANES; p++) {
                b->m.planes[p].m.mem_offset = make_fake_offset(qi, b->index, p);
            }
            if (is_dec && qi == 1 && b->m.planes[0].bytesused > 0) {
                const uint8_t *src = NULL;
                uint8_t *dst = NULL;
                int cap_ion_fd = -1;
                uint32_t w = 0, h = 0, sz = 0, hw_fmt = 0;
                pthread_mutex_lock(&g_lock);
                st = find_fd_locked(fd);
                if (st && st->q[1].use_shadow && b->index < st->q[1].count) {
                    src = st->q[1].ion_map[b->index][0];
                    dst = st->q[1].shadow_map[b->index][0];
                    cap_ion_fd = st->q[1].ion_fd[b->index][0];
                    w = st->q[1].width;
                    h = st->q[1].height;
                    sz = st->q[1].ion_len[b->index][0];
                    hw_fmt = st->hw_cap_fourcc;
                }
                pthread_mutex_unlock(&g_lock);
                if (src && dst) {
                    struct rmx_dma_buf_sync s_beg = { RMX_DMA_BUF_SYNC_START | RMX_DMA_BUF_SYNC_READ };
                    struct rmx_dma_buf_sync s_end = { RMX_DMA_BUF_SYNC_END   | RMX_DMA_BUF_SYNC_READ };
                    if (cap_ion_fd >= 0) real_ioctl(cap_ion_fd, RMX_DMA_BUF_IOCTL_SYNC, &s_beg);
                    if (hw_fmt == MTK_PIX_FMT_M21S || hw_fmt == MTK_PIX_FMT_MM21) {
                        detile_m21s_to_nv12(src, dst, w, h, sz);
                    } else {
                        size_t cp = b->m.planes[0].bytesused;
                        if (cp > sz) cp = sz;
                        memcpy(dst, src, cp);
                    }
                    if (cap_ion_fd >= 0) real_ioctl(cap_ion_fd, RMX_DMA_BUF_IOCTL_SYNC, &s_end);
                }
            }
        }
        return rc;
    }

    return real_ioctl(fd, request, arg);
}

static void *do_mmap_common(void *addr, size_t length, int prot, int flags, int fd, uint64_t offset, int is64) {
    init_syms();
    int qi = 0;
    unsigned int bi = 0, pi = 0;
    if (parse_fake_offset(offset, &qi, &bi, &pi)) {
        pthread_mutex_lock(&g_lock);
        struct v4l2_fd_state *st = find_fd_locked(fd);
        int ion_fd = -1;
        int use_shadow = 0;
        if (st && st->q[qi].shimmed && bi < st->q[qi].count && pi < st->q[qi].num_planes) {
            ion_fd = st->q[qi].ion_fd[bi][pi];
            use_shadow = st->q[qi].use_shadow;
        }
        pthread_mutex_unlock(&g_lock);
        if (ion_fd >= 0) {
            if (use_shadow) {
                void *s = real_mmap(addr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (s != MAP_FAILED) {
                    pthread_mutex_lock(&g_lock);
                    st = find_fd_locked(fd);
                    if (st && bi < st->q[qi].count && pi < st->q[qi].num_planes)
                        st->q[qi].shadow_map[bi][pi] = (uint8_t *)s;
                    pthread_mutex_unlock(&g_lock);
                }
                DBG("mmap-shadow fd=%d q=%d buf=%u plane=%u len=%zu -> %p", fd, qi, bi, pi, length, s);
                return s;
            }
            DBG("mmap-ion fd=%d q=%d buf=%u plane=%u -> ion_fd=%d len=%zu", fd, qi, bi, pi, ion_fd, length);
            return is64 ? real_mmap64(addr, length, prot, flags, ion_fd, 0)
                        : real_mmap(addr, length, prot, flags, ion_fd, 0);
        }
    }
    return is64 ? real_mmap64(addr, length, prot, flags, fd, (off64_t)offset)
                : real_mmap(addr, length, prot, flags, fd, (off_t)offset);
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    return do_mmap_common(addr, length, prot, flags, fd, (uint64_t)offset, 0);
}

void *mmap64(void *addr, size_t length, int prot, int flags, int fd, off64_t offset) {
    return do_mmap_common(addr, length, prot, flags, fd, (uint64_t)offset, 1);
}

int close(int fd) {
    init_syms();
    pthread_mutex_lock(&g_lock);
    struct v4l2_fd_state *st = find_fd_locked(fd);
    if (st) {
        free_queue_locked(&st->q[0]);
        free_queue_locked(&st->q[1]);
        st->in_use = 0;
        st->fd = -1;
    }
    pthread_mutex_unlock(&g_lock);
    return real_close(fd);
}

/* Work around FFmpeg 5.1 v4l2_context.c NULL-deref: mpv calls
 * avcodec_receive_frame() before sending the first packet, which invokes
 * poll(fd, POLLIN|POLLRDNORM|POLLPRI, 0) before capture REQBUFS/STREAMON.
 * videobuf2 returns POLLERR on an uninitialized capture queue, causing
 * FFmpeg 5.1's timeout==0 POLLERR loop to dereference ctx->buffers (NULL). */
static int filter_v4l2_poll_result(struct pollfd *fds, nfds_t nfds, int rc) {
    if (rc <= 0 || !fds) return rc;
    int adjusted = rc;
    for (nfds_t i = 0; i < nfds; i++) {
        if (fds[i].events & (POLLIN | POLLRDNORM)) {
            int uninit_dec_cap = 0;
            int is_tracked_dec = 0;
            pthread_mutex_lock(&g_lock);
            struct v4l2_fd_state *st = find_fd_locked(fds[i].fd);
            if (st && st->is_dec) {
                is_tracked_dec = 1;
                if (!st->q[1].shimmed)
                    uninit_dec_cap = 1;
            }
            pthread_mutex_unlock(&g_lock);
            if (is_tracked_dec && (fds[i].revents & POLLERR)) {
                DBG("poll dec fd=%d ev=0x%x rev=0x%x uninit_cap=%d",
                    fds[i].fd, fds[i].events, fds[i].revents, uninit_dec_cap);
            }
            if (uninit_dec_cap && (fds[i].revents & POLLERR) &&
                !(fds[i].revents & (POLLIN | POLLRDNORM | POLLPRI))) {
                fds[i].revents &= ~(POLLERR | POLLOUT | POLLWRNORM);
                if (fds[i].revents == 0 && adjusted > 0) adjusted--;
                DBG("poll suppressed pre-init POLLERR on dec fd=%d (adj=%d)", fds[i].fd, adjusted);
            }
        }
    }
    if (adjusted == 0) errno = 0;
    return adjusted;
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout) {
    init_syms();
    int rc = real_poll(fds, nfds, timeout);
    return filter_v4l2_poll_result(fds, nfds, rc);
}

int ppoll(struct pollfd *fds, nfds_t nfds, const struct timespec *tmo_p, const sigset_t *sigmask) {
    init_syms();
    int rc = real_ppoll(fds, nfds, tmo_p, sigmask);
    return filter_v4l2_poll_result(fds, nfds, rc);
}
