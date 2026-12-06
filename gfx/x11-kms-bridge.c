/*
 * x11-kms-bridge -- X11 (Xvfb) -> kms-display 帧缓冲桥接 + evdev 触摸直通
 *
 * 架构优势：
 *   - kms-display 永不退出地持有 MTK DRM CRTC，彻底免疫 SETCRTC(0)/RMFB 黑屏
 *   - Xvfb 渲染完整 X11 桌面（XFCE4 / onboard 等），通过 XDamage + XShm 仅在画面变化时
 *     把脏矩形写入 /dev/shm/kms_fb.raw，并经 /tmp/kms-fb.sock (SOCK_DGRAM) 通知刷新
 *   - 空闲时 0% CPU；支持竖屏 (--rotate 0) 与横屏 (--rotate 90 / 270)
 *   - 同进程 poll() 读取 /dev/input/event* 多点触摸，经 XTest 注入鼠标左键/拖动/双指滚动/双指右键
 *
 * 在 Debian 12 ARM64 上编译：
 *   gcc -O2 -Wall -Wextra -o /opt/kms/x11-kms-bridge x11-kms-bridge.c \
 *       -lX11 -lXext -lXdamage -lXtst -lXfixes
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <dirent.h>
#include <time.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <linux/input.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xfixes.h>

#define PHYS_W          1080
#define PHYS_H          2400
#define KMS_FB_SOCK     "/tmp/kms-fb.sock"
#define KMS_FB_SHM_PATH "/dev/shm/kms_fb.raw"
#define KMS_FB_MAGIC    0x4B4D5342u /* "KMSB" */
#define KMS_FB_CMD_BLIT   0u
#define KMS_FB_CMD_DETACH 1u

#define MAX_SLOTS 10

struct kms_fb_msg {
    uint32_t magic;
    uint32_t cmd;
    int32_t  x;
    int32_t  y;
    int32_t  w;
    int32_t  h;
};

struct rect {
    int valid;
    int x0, y0, x1, y1; /* [x0, x1) x [y0, y1) in X11 coordinates */
};

struct touch_slot {
    int active;
    int raw_x;
    int raw_y;
};

static volatile sig_atomic_t g_run = 1;
static void on_sig(int s) { (void)s; g_run = 0; }

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void rect_reset(struct rect *r) {
    r->valid = 0;
    r->x0 = r->y0 = r->x1 = r->y1 = 0;
}

static void rect_add(struct rect *r, int x, int y, int w, int h, int max_w, int max_h) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > max_w ? max_w : x + w;
    int y1 = y + h > max_h ? max_h : y + h;
    if (x0 >= x1 || y0 >= y1) return;
    if (!r->valid) {
        r->valid = 1;
        r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1;
    } else {
        if (x0 < r->x0) r->x0 = x0;
        if (y0 < r->y0) r->y0 = y0;
        if (x1 > r->x1) r->x1 = x1;
        if (y1 > r->y1) r->y1 = y1;
    }
}

/* ---- KMS DGRAM notify ---- */
static int g_kms_sock = -1;
static struct sockaddr_un g_kms_addr;

static void kms_notify(uint32_t cmd, int x, int y, int w, int h) {
    if (g_kms_sock < 0) return;
    struct kms_fb_msg msg;
    msg.magic = KMS_FB_MAGIC;
    msg.cmd = cmd;
    msg.x = x;
    msg.y = y;
    msg.w = w;
    msg.h = h;
    (void)sendto(g_kms_sock, &msg, sizeof(msg), MSG_DONTWAIT,
                 (struct sockaddr *)&g_kms_addr, sizeof(g_kms_addr));
}

/* ---- 坐标旋转映射 ---- */
static inline void x11_to_phys(int rot, int xx, int xy, int *px, int *py) {
    if (rot == 90) {
        *px = PHYS_W - 1 - xy;
        *py = xx;
    } else if (rot == 270) {
        *px = xy;
        *py = PHYS_H - 1 - xx;
    } else {
        *px = xx;
        *py = xy;
    }
}

static inline void phys_to_x11(int rot, int px, int py, int *xx, int *xy) {
    if (rot == 90) {
        *xx = py;
        *xy = PHYS_W - 1 - px;
    } else if (rot == 270) {
        *xx = PHYS_H - 1 - py;
        *xy = px;
    } else {
        *xx = px;
        *xy = py;
    }
}

/* ---- 像素复制（X11 XRGB8888 -> 物理 1080x2400 SHM，强制 Alpha=0xFF） ---- */
static void copy_region_to_shm(const uint32_t *src, int src_stride_px,
                               uint32_t *dst, int rot,
                               int x0, int y0, int x1, int y1,
                               int *out_px, int *out_py, int *out_pw, int *out_ph) {
    if (rot == 0) {
        for (int y = y0; y < y1; y++) {
            const uint32_t *srow = src + (size_t)y * src_stride_px + x0;
            uint32_t *drow = dst + (size_t)y * PHYS_W + x0;
            int n = x1 - x0;
            for (int i = 0; i < n; i++) drow[i] = srow[i] | 0xFF000000u;
        }
        *out_px = x0; *out_py = y0; *out_pw = x1 - x0; *out_ph = y1 - y0;
    } else if (rot == 90) {
        for (int y = y0; y < y1; y++) {
            const uint32_t *srow = src + (size_t)y * src_stride_px;
            int px = PHYS_W - 1 - y;
            for (int x = x0; x < x1; x++) {
                dst[(size_t)x * PHYS_W + px] = srow[x] | 0xFF000000u;
            }
        }
        *out_px = PHYS_W - y1;
        *out_py = x0;
        *out_pw = y1 - y0;
        *out_ph = x1 - x0;
    } else { /* rot == 270 */
        for (int y = y0; y < y1; y++) {
            const uint32_t *srow = src + (size_t)y * src_stride_px;
            int px = y;
            for (int x = x0; x < x1; x++) {
                int py = PHYS_H - 1 - x;
                dst[(size_t)py * PHYS_W + px] = srow[x] | 0xFF000000u;
            }
        }
        *out_px = y0;
        *out_py = PHYS_H - x1;
        *out_pw = y1 - y0;
        *out_ph = x1 - x0;
    }
}

/* ---- 叠加 X11 光标 ---- */
static void overlay_cursor(uint32_t *dst, int rot, XFixesCursorImage *cur,
                           int x_w, int x_h, struct rect *cur_rect) {
    rect_reset(cur_rect);
    if (!cur || !cur->pixels || cur->width == 0 || cur->height == 0) return;

    int cx0 = (int)cur->x - (int)cur->xhot;
    int cy0 = (int)cur->y - (int)cur->yhot;
    rect_add(cur_rect, cx0, cy0, cur->width, cur->height, x_w, x_h);
    if (!cur_rect->valid) return;

    for (int j = 0; j < (int)cur->height; j++) {
        int xy = cy0 + j;
        if (xy < 0 || xy >= x_h) continue;
        for (int i = 0; i < (int)cur->width; i++) {
            int xx = cx0 + i;
            if (xx < 0 || xx >= x_w) continue;
            /* XFixesCursorImage pixels are unsigned long (premultiplied ARGB32) */
            uint32_t sp = (uint32_t)cur->pixels[(size_t)j * cur->width + i];
            unsigned int a = (sp >> 24) & 0xFFu;
            if (a == 0) continue;

            int px, py;
            x11_to_phys(rot, xx, xy, &px, &py);
            uint32_t *dp = &dst[(size_t)py * PHYS_W + px];
            if (a == 255) {
                *dp = sp | 0xFF000000u;
            } else {
                uint32_t d = *dp;
                unsigned int inv = 255u - a;
                unsigned int sr = (sp >> 16) & 0xFFu;
                unsigned int sg = (sp >> 8) & 0xFFu;
                unsigned int sb = sp & 0xFFu;
                unsigned int dr = (d >> 16) & 0xFFu;
                unsigned int dg = (d >> 8) & 0xFFu;
                unsigned int db = d & 0xFFu;
                unsigned int r = sr + (dr * inv) / 255u;
                unsigned int g = sg + (dg * inv) / 255u;
                unsigned int b = sb + (db * inv) / 255u;
                if (r > 255) r = 255;
                if (g > 255) g = 255;
                if (b > 255) b = 255;
                *dp = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
}

/* ---- 自动查找触摸屏设备 ---- */
static int find_touch(char *path, size_t len, int *min_x, int *max_x, int *min_y, int *max_y) {
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char p[256];
        snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;

        unsigned long absbits[8] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) >= 0) {
            int idx = ABS_MT_POSITION_X / (int)(8 * sizeof(long));
            int bit = ABS_MT_POSITION_X % (int)(8 * sizeof(long));
            if (absbits[idx] & (1UL << bit)) {
                struct input_absinfo ai;
                *min_x = 0; *max_x = PHYS_W - 1;
                *min_y = 0; *max_y = PHYS_H - 1;
                if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0 && ai.maximum > ai.minimum) {
                    *min_x = ai.minimum; *max_x = ai.maximum;
                }
                if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0 && ai.maximum > ai.minimum) {
                    *min_y = ai.minimum; *max_y = ai.maximum;
                }
                snprintf(path, len, "%s", p);
                found = fd;
                break;
            }
        }
        close(fd);
    }
    closedir(d);
    return found;
}

static inline int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int map_range(int v, int in_min, int in_max, int out_max) {
    if (in_max <= in_min) return clamp_int(v, 0, out_max);
    long long num = (long long)(v - in_min) * out_max;
    return clamp_int((int)(num / (in_max - in_min)), 0, out_max);
}

int main(int argc, char **argv) {
    const char *disp_name = getenv("DISPLAY");
    if (!disp_name || !*disp_name) disp_name = ":0";
    int rot = 0;
    int fps = 30;
    int show_cursor = 1;
    int enable_touch = 1;

    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-d") || !strcmp(argv[i], "--display")) && i + 1 < argc) {
            disp_name = argv[++i];
        } else if ((!strcmp(argv[i], "-r") || !strcmp(argv[i], "--rotate")) && i + 1 < argc) {
            rot = atoi(argv[++i]);
        } else if ((!strcmp(argv[i], "-f") || !strcmp(argv[i], "--fps")) && i + 1 < argc) {
            fps = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--no-cursor")) {
            show_cursor = 0;
        } else if (!strcmp(argv[i], "--no-touch")) {
            enable_touch = 0;
        }
    }
    if (rot != 0 && rot != 90 && rot != 270) rot = 0;
    if (fps < 5) fps = 5;
    if (fps > 60) fps = 60;
    const long long frame_ms = 1000 / fps;

    setvbuf(stderr, NULL, _IOLBF, 0);
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    /* 1. 连接 X11 (重试 5 秒等待 Xvfb 就绪) */
    Display *dpy = NULL;
    for (int tries = 0; tries < 50 && g_run; tries++) {
        dpy = XOpenDisplay(disp_name);
        if (dpy) break;
        usleep(100000);
    }
    if (!dpy) {
        fprintf(stderr, "x11-kms-bridge: cannot open display %s\n", disp_name);
        return 1;
    }

    int scr = DefaultScreen(dpy);
    Window root = RootWindow(dpy, scr);
    int x_w = DisplayWidth(dpy, scr);
    int x_h = DisplayHeight(dpy, scr);
    int exp_w = (rot == 0) ? PHYS_W : PHYS_H;
    int exp_h = (rot == 0) ? PHYS_H : PHYS_W;
    if (x_w != exp_w || x_h != exp_h) {
        fprintf(stderr, "x11-kms-bridge: display %dx%d != expected %dx%d for rotate=%d\n",
                x_w, x_h, exp_w, exp_h, rot);
        XCloseDisplay(dpy);
        return 1;
    }

    /* 2. 初始化 /dev/shm/kms_fb.raw 与 /tmp/kms-fb.sock */
    const size_t fb_bytes = (size_t)PHYS_W * (size_t)PHYS_H * 4u;
    int shm_fd = open(KMS_FB_SHM_PATH, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (shm_fd < 0) {
        fprintf(stderr, "x11-kms-bridge: open %s failed: %s\n", KMS_FB_SHM_PATH, strerror(errno));
        XCloseDisplay(dpy);
        return 1;
    }
    if (ftruncate(shm_fd, (off_t)fb_bytes) < 0) {
        fprintf(stderr, "x11-kms-bridge: ftruncate failed: %s\n", strerror(errno));
        close(shm_fd);
        XCloseDisplay(dpy);
        return 1;
    }
    uint32_t *kms_shm = mmap(NULL, fb_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (kms_shm == MAP_FAILED) {
        fprintf(stderr, "x11-kms-bridge: mmap shm failed: %s\n", strerror(errno));
        close(shm_fd);
        XCloseDisplay(dpy);
        return 1;
    }

    g_kms_sock = socket(AF_UNIX, SOCK_DGRAM, 0);
    memset(&g_kms_addr, 0, sizeof(g_kms_addr));
    g_kms_addr.sun_family = AF_UNIX;
    strncpy(g_kms_addr.sun_path, KMS_FB_SOCK, sizeof(g_kms_addr.sun_path) - 1);
    /* 先通知 kms-display 解除旧 mmap（防止上次异常退出残留旧 inode） */
    kms_notify(KMS_FB_CMD_DETACH, 0, 0, 0, 0);

    /* 3. 初始化 XShm */
    int use_xshm = 0;
    XShmSegmentInfo shminfo;
    memset(&shminfo, 0, sizeof(shminfo));
    XImage *ximg = NULL;
    if (XShmQueryExtension(dpy)) {
        ximg = XShmCreateImage(dpy, DefaultVisual(dpy, scr),
                               (unsigned int)DefaultDepth(dpy, scr),
                               ZPixmap, NULL, &shminfo,
                               (unsigned int)x_w, (unsigned int)x_h);
        if (ximg) {
            shminfo.shmid = shmget(IPC_PRIVATE,
                                   (size_t)ximg->bytes_per_line * (size_t)ximg->height,
                                   IPC_CREAT | 0600);
            if (shminfo.shmid >= 0) {
                shminfo.shmaddr = ximg->data = shmat(shminfo.shmid, NULL, 0);
                shminfo.readOnly = False;
                if (shminfo.shmaddr != (void *)-1 && XShmAttach(dpy, &shminfo)) {
                    XSync(dpy, False);
                    shmctl(shminfo.shmid, IPC_RMID, NULL);
                    use_xshm = 1;
                }
            }
        }
    }
    if (!use_xshm) {
        if (ximg) { XDestroyImage(ximg); ximg = NULL; }
        fprintf(stderr, "x11-kms-bridge: XShm unavailable, falling back to XGetImage\n");
    }

    /* 4. 初始化 XDamage 与 XFixes */
    int dmg_ev_base = 0, dmg_err_base = 0;
    int has_damage = XDamageQueryExtension(dpy, &dmg_ev_base, &dmg_err_base);
    Damage damage = 0;
    if (has_damage) {
        damage = XDamageCreate(dpy, root, XDamageReportRawRectangles);
    }

    int fixes_ev_base = 0, fixes_err_base = 0;
    int has_fixes = show_cursor && XFixesQueryExtension(dpy, &fixes_ev_base, &fixes_err_base);
    if (has_fixes) {
        XFixesSelectCursorInput(dpy, root, XFixesDisplayCursorNotifyMask);
    }

    /* 5. 初始化触摸屏 */
    int touch_fd = -1;
    int t_min_x = 0, t_max_x = PHYS_W - 1, t_min_y = 0, t_max_y = PHYS_H - 1;
    char t_path[256] = "(disabled)";
    if (enable_touch) {
        touch_fd = find_touch(t_path, sizeof(t_path), &t_min_x, &t_max_x, &t_min_y, &t_max_y);
        if (touch_fd < 0) {
            fprintf(stderr, "x11-kms-bridge: WARN: no touch device found\n");
        }
    }

    fprintf(stderr, "x11-kms-bridge: ready disp=%s %dx%d rot=%d fps=%d xshm=%d damage=%d fixes=%d touch=%s (%d..%d, %d..%d)\n",
            disp_name, x_w, x_h, rot, fps, use_xshm, has_damage, has_fixes,
            t_path, t_min_x, t_max_x, t_min_y, t_max_y);

    /* 触摸状态 */
    struct touch_slot slots[MAX_SLOTS];
    memset(slots, 0, sizeof(slots));
    int cur_slot = 0;
    int btn1_down = 0;
    int two_finger = 0;
    int tf_start_x = 0, tf_start_y = 0;
    int tf_last_scroll_y = 0;
    int tf_moved = 0;
    int last_x11_x = x_w / 2, last_x11_y = x_h / 2;

    /* 渲染状态 */
    struct rect dirty, prev_cur_rect;
    rect_reset(&dirty);
    rect_reset(&prev_cur_rect);
    rect_add(&dirty, 0, 0, x_w, x_h, x_w, x_h); /* 首帧全屏刷新 */
    long long last_blit = 0;
    int x11_fd = ConnectionNumber(dpy);

    while (g_run) {
        int timeout_ms = 100;
        if (dirty.valid) {
            long long elapsed = now_ms() - last_blit;
            timeout_ms = (elapsed >= frame_ms) ? 0 : (int)(frame_ms - elapsed);
        } else if (!has_damage) {
            timeout_ms = (int)frame_ms;
        }

        struct pollfd pfds[2];
        int nfds = 0;
        pfds[nfds].fd = x11_fd;
        pfds[nfds].events = POLLIN;
        nfds++;
        if (touch_fd >= 0) {
            pfds[nfds].fd = touch_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }

        if (timeout_ms > 0) {
            (void)poll(pfds, (nfds_t)nfds, timeout_ms);
        }

        /* ---- 处理触摸事件 ---- */
        if (touch_fd >= 0) {
            struct input_event ev;
            int need_flush = 0;
            while (read(touch_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_ABS) {
                    switch (ev.code) {
                    case ABS_MT_SLOT:
                        if (ev.value >= 0 && ev.value < MAX_SLOTS) cur_slot = ev.value;
                        break;
                    case ABS_MT_TRACKING_ID:
                        slots[cur_slot].active = (ev.value != -1);
                        break;
                    case ABS_MT_POSITION_X:
                        slots[cur_slot].raw_x = ev.value;
                        break;
                    case ABS_MT_POSITION_Y:
                        slots[cur_slot].raw_y = ev.value;
                        break;
                    }
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    int active_cnt = 0;
                    int first_idx = -1, second_idx = -1;
                    for (int i = 0; i < MAX_SLOTS; i++) {
                        if (slots[i].active) {
                            if (first_idx < 0) first_idx = i;
                            else if (second_idx < 0) second_idx = i;
                            active_cnt++;
                        }
                    }

                    if (active_cnt >= 2) {
                        int px1 = map_range(slots[first_idx].raw_x, t_min_x, t_max_x, PHYS_W - 1);
                        int py1 = map_range(slots[first_idx].raw_y, t_min_y, t_max_y, PHYS_H - 1);
                        int px2 = map_range(slots[second_idx].raw_x, t_min_x, t_max_x, PHYS_W - 1);
                        int py2 = map_range(slots[second_idx].raw_y, t_min_y, t_max_y, PHYS_H - 1);
                        int xx1, xy1, xx2, xy2;
                        phys_to_x11(rot, px1, py1, &xx1, &xy1);
                        phys_to_x11(rot, px2, py2, &xx2, &xy2);
                        int avg_x = (xx1 + xx2) / 2;
                        int avg_y = (xy1 + xy2) / 2;

                        if (!two_finger) {
                            if (btn1_down) {
                                XTestFakeButtonEvent(dpy, 1, False, CurrentTime);
                                btn1_down = 0;
                            }
                            two_finger = 1;
                            tf_start_x = avg_x;
                            tf_start_y = avg_y;
                            tf_last_scroll_y = avg_y;
                            tf_moved = 0;
                            XTestFakeMotionEvent(dpy, -1, avg_x, avg_y, CurrentTime);
                            last_x11_x = avg_x; last_x11_y = avg_y;
                            need_flush = 1;
                        } else {
                            if (abs(avg_x - tf_start_x) > 30 || abs(avg_y - tf_start_y) > 30) {
                                tf_moved = 1;
                            }
                            int dy = avg_y - tf_last_scroll_y;
                            while (dy >= 45) {
                                /* 手指向下划 -> 页面向上滚 (Button 4) */
                                XTestFakeButtonEvent(dpy, 4, True, CurrentTime);
                                XTestFakeButtonEvent(dpy, 4, False, CurrentTime);
                                tf_last_scroll_y += 45;
                                dy -= 45;
                                tf_moved = 1;
                                need_flush = 1;
                            }
                            while (dy <= -45) {
                                /* 手指向上划 -> 页面向下滚 (Button 5) */
                                XTestFakeButtonEvent(dpy, 5, True, CurrentTime);
                                XTestFakeButtonEvent(dpy, 5, False, CurrentTime);
                                tf_last_scroll_y -= 45;
                                dy += 45;
                                tf_moved = 1;
                                need_flush = 1;
                            }
                        }
                    } else if (active_cnt == 1) {
                        if (!two_finger) {
                            int px = map_range(slots[first_idx].raw_x, t_min_x, t_max_x, PHYS_W - 1);
                            int py = map_range(slots[first_idx].raw_y, t_min_y, t_max_y, PHYS_H - 1);
                            int xx, xy;
                            phys_to_x11(rot, px, py, &xx, &xy);
                            XTestFakeMotionEvent(dpy, -1, xx, xy, CurrentTime);
                            last_x11_x = xx; last_x11_y = xy;
                            if (!btn1_down) {
                                XTestFakeButtonEvent(dpy, 1, True, CurrentTime);
                                btn1_down = 1;
                            }
                            need_flush = 1;
                        }
                    } else { /* active_cnt == 0 */
                        if (two_finger) {
                            if (!tf_moved) {
                                /* 双指轻点 -> 右键菜单 */
                                XTestFakeMotionEvent(dpy, -1, last_x11_x, last_x11_y, CurrentTime);
                                XTestFakeButtonEvent(dpy, 3, True, CurrentTime);
                                XTestFakeButtonEvent(dpy, 3, False, CurrentTime);
                                need_flush = 1;
                            }
                            two_finger = 0;
                        } else if (btn1_down) {
                            XTestFakeButtonEvent(dpy, 1, False, CurrentTime);
                            btn1_down = 0;
                            need_flush = 1;
                        }
                    }
                }
            }
            if (need_flush) {
                XFlush(dpy);
                if (has_fixes && prev_cur_rect.valid) {
                    rect_add(&dirty, prev_cur_rect.x0, prev_cur_rect.y0,
                             prev_cur_rect.x1 - prev_cur_rect.x0,
                             prev_cur_rect.y1 - prev_cur_rect.y0, x_w, x_h);
                }
                if (has_fixes) {
                    /* 触发光标新位置重绘 */
                    rect_add(&dirty, last_x11_x - 32, last_x11_y - 32, 64, 64, x_w, x_h);
                }
            }
        }

        /* ---- 处理 X11 Damage / Cursor 事件 ---- */
        int got_dmg = 0;
        while (XPending(dpy) > 0) {
            XEvent xev;
            XNextEvent(dpy, &xev);
            if (has_damage && xev.type == dmg_ev_base + XDamageNotify) {
                XDamageNotifyEvent *dev = (XDamageNotifyEvent *)&xev;
                rect_add(&dirty, dev->area.x, dev->area.y,
                         dev->area.width, dev->area.height, x_w, x_h);
                got_dmg = 1;
            } else if (has_fixes && xev.type == fixes_ev_base + XFixesCursorNotify) {
                if (prev_cur_rect.valid) {
                    rect_add(&dirty, prev_cur_rect.x0, prev_cur_rect.y0,
                             prev_cur_rect.x1 - prev_cur_rect.x0,
                             prev_cur_rect.y1 - prev_cur_rect.y0, x_w, x_h);
                }
                rect_add(&dirty, last_x11_x - 32, last_x11_y - 32, 64, 64, x_w, x_h);
            }
        }
        if (got_dmg) {
            XDamageSubtract(dpy, damage, None, None);
        }

        if (!has_damage && now_ms() - last_blit >= frame_ms) {
            rect_add(&dirty, 0, 0, x_w, x_h, x_w, x_h);
        }

        /* ---- 合并脏矩形并推送到 kms-display ---- */
        long long t_now = now_ms();
        if (dirty.valid && (t_now - last_blit >= frame_ms)) {
            /* 合并旧光标区域以便擦除残影 */
            if (has_fixes && prev_cur_rect.valid) {
                rect_add(&dirty, prev_cur_rect.x0, prev_cur_rect.y0,
                         prev_cur_rect.x1 - prev_cur_rect.x0,
                         prev_cur_rect.y1 - prev_cur_rect.y0, x_w, x_h);
            }

            XFixesCursorImage *cur = has_fixes ? XFixesGetCursorImage(dpy) : NULL;
            if (cur) {
                rect_add(&dirty, (int)cur->x - (int)cur->xhot,
                         (int)cur->y - (int)cur->yhot,
                         (int)cur->width, (int)cur->height, x_w, x_h);
            }

            int px = 0, py = 0, pw = 0, ph = 0;
            if (use_xshm && XShmGetImage(dpy, root, ximg, 0, 0, AllPlanes)) {
                copy_region_to_shm((const uint32_t *)ximg->data, ximg->bytes_per_line / 4,
                                   kms_shm, rot,
                                   dirty.x0, dirty.y0, dirty.x1, dirty.y1,
                                   &px, &py, &pw, &ph);
            } else {
                int gw = dirty.x1 - dirty.x0;
                int gh = dirty.y1 - dirty.y0;
                XImage *tmp = XGetImage(dpy, root, dirty.x0, dirty.y0,
                                        (unsigned int)gw, (unsigned int)gh,
                                        AllPlanes, ZPixmap);
                if (tmp) {
                    /* 把子图按偏移写回 */
                    if (rot == 0) {
                        for (int row = 0; row < gh; row++) {
                            const uint32_t *srow = (const uint32_t *)(tmp->data + (size_t)row * tmp->bytes_per_line);
                            uint32_t *drow = kms_shm + (size_t)(dirty.y0 + row) * PHYS_W + dirty.x0;
                            for (int i = 0; i < gw; i++) drow[i] = srow[i] | 0xFF000000u;
                        }
                        px = dirty.x0; py = dirty.y0; pw = gw; ph = gh;
                    } else {
                        for (int row = 0; row < gh; row++) {
                            const uint32_t *srow = (const uint32_t *)(tmp->data + (size_t)row * tmp->bytes_per_line);
                            for (int col = 0; col < gw; col++) {
                                int ox, oy;
                                x11_to_phys(rot, dirty.x0 + col, dirty.y0 + row, &ox, &oy);
                                kms_shm[(size_t)oy * PHYS_W + ox] = srow[col] | 0xFF000000u;
                            }
                        }
                        px = 0; py = 0; pw = PHYS_W; ph = PHYS_H;
                    }
                    XDestroyImage(tmp);
                }
            }

            if (cur) {
                overlay_cursor(kms_shm, rot, cur, x_w, x_h, &prev_cur_rect);
                XFree(cur);
            }

            if (pw > 0 && ph > 0) {
                kms_notify(KMS_FB_CMD_BLIT, px, py, pw, ph);
            }
            rect_reset(&dirty);
            last_blit = t_now;
        }
    }

    /* 清理退出（不动 kms-display CRTC） */
    if (btn1_down) {
        XTestFakeButtonEvent(dpy, 1, False, CurrentTime);
        XFlush(dpy);
    }
    kms_notify(KMS_FB_CMD_DETACH, 0, 0, 0, 0);
    if (touch_fd >= 0) close(touch_fd);
    if (damage) XDamageDestroy(dpy, damage);
    if (use_xshm && ximg) {
        XShmDetach(dpy, &shminfo);
        XDestroyImage(ximg);
        shmdt(shminfo.shmaddr);
    }
    XCloseDisplay(dpy);
    munmap(kms_shm, fb_bytes);
    close(shm_fd);
    unlink(KMS_FB_SHM_PATH);
    if (g_kms_sock >= 0) close(g_kms_sock);
    fprintf(stderr, "x11-kms-bridge: exited cleanly\n");
    return 0;
}
