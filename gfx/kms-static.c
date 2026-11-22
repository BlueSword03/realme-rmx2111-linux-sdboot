/*
 * RMX2111 最小 KMS 测试 —— 纯静态版
 *
 * 不依赖 libdrm，直接调用 DRM ioctl。
 * 编译后是完全静态的 aarch64 程序，任何环境都能跑。
 *
 * 用法: kms-static [颜色hex]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <stdint.h>

/* ---- DRM 常量（避免依赖 libdrm 头文件）---- */
#define DRM_IOCTL_BASE          'd'
#define DRM_COMMAND_BASE        0x40

#define DRM_IO(nr)              _IO(DRM_IOCTL_BASE, nr)
#define DRM_IOWR(nr,type)       _IOWR(DRM_IOCTL_BASE, nr, type)

/* drm_mode_create_dumb */
struct drm_mode_create_dumb {
    uint32_t height;
    uint32_t width;
    uint32_t bpp;
    uint32_t flags;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
};

/* drm_mode_map_dumb */
struct drm_mode_map_dumb {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

/* drm_mode_destroy_dumb */
struct drm_mode_destroy_dumb {
    uint32_t handle;
};

#define DRM_IOCTL_MODE_CREATE_DUMB  DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMB     DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_MODE_DESTROY_DUMB DRM_IOWR(0xB4, struct drm_mode_destroy_dumb)

/* drm_mode_card_res */
struct drm_mode_card_res {
    uint64_t fb_id_ptr;
    uint64_t crtc_id_ptr;
    uint64_t connector_id_ptr;
    uint64_t encoder_id_ptr;
    uint32_t count_fbs;
    uint32_t count_crtcs;
    uint32_t count_connectors;
    uint32_t count_encoders;
    uint32_t min_width, max_width;
    uint32_t min_height, max_height;
};
#define DRM_IOCTL_MODE_GETRESOURCES DRM_IOWR(0xA0, struct drm_mode_card_res)

/* drm_mode_get_connector */
struct drm_mode_get_connector {
    uint64_t encoders_ptr;
    uint64_t modes_ptr;
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint32_t count_modes;
    uint32_t count_props;
    uint32_t count_encoders;
    uint32_t encoder_id;
    uint32_t connector_id;
    uint32_t connector_type;
    uint32_t connector_type_id;
    uint32_t connection;
    uint32_t mm_width, mm_height;
    uint32_t subpixel;
    uint32_t pad;
};
#define DRM_IOCTL_MODE_GETCONNECTOR DRM_IOWR(0xA7, struct drm_mode_get_connector)

/* drm_mode_modeinfo */
struct drm_mode_modeinfo {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh;
    uint32_t flags;
    uint32_t type;
    char name[32];
};

/* drm_mode_crtc */
struct drm_mode_crtc {
    uint64_t set_connectors_ptr;
    uint32_t count_connectors;
    uint32_t crtc_id;
    uint32_t fb_id;
    uint32_t x, y;
    uint32_t gamma_size;
    uint32_t mode_valid;
    struct drm_mode_modeinfo mode;
};
#define DRM_IOCTL_MODE_SETCRTC DRM_IOWR(0xA2, struct drm_mode_crtc)

/* drm_mode_fb_cmd */
struct drm_mode_fb_cmd {
    uint32_t fb_id;
    uint32_t width, height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t depth;
    uint32_t handle;
};
#define DRM_IOCTL_MODE_ADDFB DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_RMFB  DRM_IOWR(0xAF, uint32_t)

static const char *conn_status[] = {
    "connected", "disconnected", "unknown", "unknown"
};

int main(int argc, char **argv) {
    const char *dev = "/dev/dri/card0";
    unsigned int color = 0x0000FF;
    if (argc > 1) color = strtoul(argv[1], NULL, 16);

    printf("=== RMX2111 KMS Test (static) ===\n\n");

    printf("[1] 打开 %s\n", dev);
    int fd = open(dev, O_RDWR);
    if (fd < 0) {
        printf("  FAIL: %s\n", strerror(errno));
        return 1;
    }
    printf("  OK fd=%d\n\n", fd);

    /* 获取资源 */
    printf("[2] 枚举资源\n");
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        printf("  GETRESOURCES FAIL: %s\n", strerror(errno));
        close(fd); return 1;
    }

    uint32_t crtcs[16], connectors[16], encoders[16], fbs[16];
    memset(crtcs, 0, sizeof(crtcs));
    memset(connectors, 0, sizeof(connectors));
    memset(encoders, 0, sizeof(encoders));
    memset(fbs, 0, sizeof(fbs));

    /* 关键：每次调用前必须重新设置【全部】ptr 和对应的 count。
     * 第一次调用返回的 count_fbs/count_encoders 若不处理，
     * 内核会尝试写入 ptr=0 的地址，返回 EFAULT (Bad address)。
     */
    uint32_t n_fb   = res.count_fbs > 16 ? 16 : res.count_fbs;
    uint32_t n_crtc = res.count_crtcs > 16 ? 16 : res.count_crtcs;
    uint32_t n_conn = res.count_connectors > 16 ? 16 : res.count_connectors;
    uint32_t n_enc  = res.count_encoders > 16 ? 16 : res.count_encoders;

    memset(&res, 0, sizeof(res));
    res.fb_id_ptr        = (uint64_t)(uintptr_t)fbs;
    res.crtc_id_ptr      = (uint64_t)(uintptr_t)crtcs;
    res.connector_id_ptr = (uint64_t)(uintptr_t)connectors;
    res.encoder_id_ptr   = (uint64_t)(uintptr_t)encoders;
    res.count_fbs        = n_fb;
    res.count_crtcs      = n_crtc;
    res.count_connectors = n_conn;
    res.count_encoders   = n_enc;

    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        printf("  GETRESOURCES(2) FAIL: %s (errno=%d)\n", strerror(errno), errno);
        close(fd); return 1;
    }

    printf("  CRTCs      : %u —", res.count_crtcs);
    for (unsigned i = 0; i < res.count_crtcs && i < 16; i++) printf(" %u", crtcs[i]);
    printf("\n  Connectors : %u —", res.count_connectors);
    for (unsigned i = 0; i < res.count_connectors && i < 16; i++) printf(" %u", connectors[i]);
    printf("\n  FBs        : %u\n  Encoders   : %u\n", res.count_fbs, res.count_encoders);
    printf("  尺寸范围   : %ux%u ~ %ux%u\n\n",
           res.min_width, res.min_height, res.max_width, res.max_height);

    /* 找 connected connector */
    printf("[3] 检查 Connector\n");
    int target = -1;
    struct drm_mode_modeinfo best_mode;
    memset(&best_mode, 0, sizeof(best_mode));
    uint32_t target_id = 0;

    for (unsigned i = 0; i < res.count_connectors && i < 16; i++) {
        /* ---- 第一遍：只查状态（所有 ptr 清零，count 清零） ---- */
        struct drm_mode_get_connector conn;
        memset(&conn, 0, sizeof(conn));
        conn.connector_id = connectors[i];

        if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) {
            printf("  Connector %-3u GETCONNECTOR FAIL: %s\n",
                   connectors[i], strerror(errno));
            continue;
        }

        uint32_t n_modes = conn.count_modes;
        uint32_t n_enc   = conn.count_encoders;
        uint32_t n_props = conn.count_props;

        printf("  Connector %-3u type=%-3u status=%-12s modes=%u enc=%u props=%u\n",
               conn.connector_id, conn.connector_type,
               conn_status[conn.connection & 3],
               n_modes, n_enc, n_props);

        if (conn.connection != 1 || n_modes == 0 || target >= 0) {
            continue;   /* 跳过不是 connected 的 */
        }

        /* ---- 第二遍：读 mode（重新构造结构，所有 ptr/count 都要给对）---- */
        struct drm_mode_modeinfo modes[32];
        uint32_t encs[8];
        memset(modes, 0, sizeof(modes));
        memset(encs, 0, sizeof(encs));

        struct drm_mode_get_connector c2;
        memset(&c2, 0, sizeof(c2));
        c2.connector_id     = connectors[i];
        c2.modes_ptr        = (uint64_t)(uintptr_t)modes;
        c2.count_modes      = n_modes > 32 ? 32 : n_modes;
        c2.encoders_ptr     = (uint64_t)(uintptr_t)encs;
        c2.count_encoders   = n_enc > 8 ? 8 : n_enc;
        /* props 不读，ptr=0 且 count=0 */

        if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c2) < 0) {
            printf("    读 mode 失败: %s\n", strerror(errno));
            continue;
        }

        if (c2.count_modes > 0) {
            best_mode = modes[0];
            target = i;
            target_id = c2.connector_id;
            printf("    → ✓ 选中，mode: %ux%u @%uHz\n",
                   modes[0].hdisplay, modes[0].vdisplay, modes[0].vrefresh);
            for (uint32_t m = 1; m < c2.count_modes && m < 5; m++) {
                printf("      其他: %ux%u @%uHz\n",
                       modes[m].hdisplay, modes[m].vdisplay, modes[m].vrefresh);
            }
        }
    }

    if (target < 0) {
        printf("\n  ✗ 没有可用的 connected connector\n");
        close(fd); return 1;
    }

    int w = best_mode.hdisplay;
    int h = best_mode.vdisplay;
    printf("\n[4] 创建 %dx%d dumb buffer\n", w, h);

    struct drm_mode_create_dumb creq;
    memset(&creq, 0, sizeof(creq));
    creq.width = w;
    creq.height = h;
    creq.bpp = 32;

    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
        printf("  CREATE_DUMB FAIL: %s\n", strerror(errno));
        close(fd); return 1;
    }
    printf("  handle=%u pitch=%u size=%llu\n",
           creq.handle, creq.pitch, (unsigned long long)creq.size);

    /* 创建 FB */
    struct drm_mode_fb_cmd fb;
    memset(&fb, 0, sizeof(fb));
    fb.width = w;
    fb.height = h;
    fb.bpp = 32;
    fb.depth = 24;
    fb.pitch = creq.pitch;
    fb.handle = creq.handle;

    if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &fb) < 0) {
        printf("  ADDFB FAIL: %s\n", strerror(errno));
        ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &creq);
        close(fd); return 1;
    }
    printf("  fb_id=%u\n", fb.fb_id);

    /* 映射 */
    struct drm_mode_map_dumb mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.handle = creq.handle;
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
        printf("  MAP_DUMB FAIL: %s\n", strerror(errno));
        goto cleanup_fb;
    }

    void *map = mmap(0, creq.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mreq.offset);
    if (map == MAP_FAILED) {
        printf("  mmap FAIL: %s\n", strerror(errno));
        goto cleanup_fb;
    }

    /* 填充：上半 color，下半白 */
    uint32_t *px = (uint32_t *)map;
    int pitch_px = creq.pitch / 4;
    for (int y = 0; y < h; y++) {
        uint32_t c = (y < h / 2) ? (color | 0xFF000000) : 0xFFFFFFFF;
        for (int x = 0; x < w; x++) px[(size_t)y * pitch_px + x] = c;
    }
    printf("  已填充 0x%06X / 白色\n", color);

    printf("\n[5] 设置 CRTC\n");
    struct drm_mode_crtc crtc;
    memset(&crtc, 0, sizeof(crtc));
    crtc.crtc_id = crtcs[0];
    crtc.fb_id = fb.fb_id;
    crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&target_id;
    crtc.count_connectors = 1;
    crtc.mode_valid = 1;
    memcpy(&crtc.mode, &best_mode, sizeof(best_mode));

    if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc) < 0) {
        printf("  SETCRTC FAIL: %s (errno=%d)\n", strerror(errno), errno);
        munmap(map, creq.size);
        goto cleanup_fb;
    }

    printf("  ✓ 成功！屏幕应变色\n");

    /* 关键：默认保持显示不退出，避免 RMFB 导致黑屏
     * 传第二个参数可指定秒数，0 = 永久保持
     */
    int hold = 0;
    if (argc > 2) hold = atoi(argv[2]);
    else hold = -1;   /* 默认永久 */

    if (hold == 0 || hold < 0) {
        printf("  保持显示中（Ctrl-C 退出，退出后会黑屏）\n");
        fflush(stdout);
        for (;;) pause();
    } else {
        printf("  （%d 秒后退出）\n", hold);
        sleep(hold);
    }

cleanup_fb:
    /* 重要教训：绝对不要用 SETCRTC(fb_id=0) 关闭 CRTC！
     * 这会触发 MTK DRM 的 panel_disable()，导致面板断电，
     * 之后 connector 变成 disconnected，再也恢复不了。
     *
     * 正确做法：保持 CRTC 运行，只清理我们自己的资源。
     * 甚至可以不清理 —— 进程退出后 fd 关闭，内核会自动回收 framebuffer。
     */
    /* 什么都不做！
     * 不要 munmap、不要 DESTROY_DUMB、不要 RMFB。
     * 一旦释放 CRTC 正在扫描的显存，屏幕立刻变黑且无法恢复。
     * 直接 _exit() 让内核在进程结束时回收。
     */
    _exit(0);

    printf("\n=== 结束 ===\n");
    return 0;
}
