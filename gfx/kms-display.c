/*
 * kms-display v2 -- RMX2111 resident display engine (minimal compositor)
 *
 * v1 wrote straight into the visible buffer. v2 adds:
 *   - two frame buffers (draw buffer + scan buffer)
 *   - dirty-rectangle tracking, only the changed span is copied per commit
 *   - a command queue: every client only enqueues, one thread draws
 *   - page flip when the driver allows it, otherwise copy-into-scan-buffer
 *   - safe teardown: never RMFB / DESTROY_DUMB / SETCRTC(fb_id = 0)
 *
 * Commands (one per line):
 *   clear COLOR | fill COLOR
 *   rect X Y W H COLOR
 *   line X Y W H COLOR
 *   frame X Y W H THICKNESS COLOR
 *   text X Y SCALE [COLOR] TEXT     COLOR optional, defaults to white
 *   seek X Y W H                    declare the next repaint area (no smear)
 *   bright N                        backlight 1..2047, clamped
 *   quit                            debug only; screen goes dark, reboot needed
 *
 * Usage:
 *   kms-display             foreground
 *   kms-display --daemon    background, prints pid
 *   kms-display --selftest  light up the panel for 3s then exit
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <poll.h>
#include <sys/time.h>
#include <pthread.h>

/* ---- DRM ---- */
#define DRM_IOCTL_BASE 'd'
#define DRM_IOWR(nr,type) _IOWR(DRM_IOCTL_BASE, nr, type)

struct drm_mode_create_dumb { uint32_t height,width,bpp,flags,handle,pitch; uint64_t size; };
struct drm_mode_map_dumb { uint32_t handle,pad; uint64_t offset; };
struct drm_mode_destroy_dumb { uint32_t handle; };
struct drm_mode_card_res {
    uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
    uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
    uint32_t min_width, max_width, min_height, max_height;
};
struct drm_mode_get_connector {
    uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
    uint32_t count_modes, count_props, count_encoders;
    uint32_t encoder_id, connector_id, connector_type, connector_type_id;
    uint32_t connection, mm_width, mm_height, subpixel, pad;
};
struct drm_mode_modeinfo {
    uint32_t clock; uint16_t hdisplay,hsync_start,hsync_end,htotal,hskew;
    uint16_t vdisplay,vsync_start,vsync_end,vtotal,vscan;
    uint32_t vrefresh,flags,type; char name[32];
};
struct drm_mode_crtc {
    uint64_t set_connectors_ptr; uint32_t count_connectors, crtc_id, fb_id, x, y;
    uint32_t gamma_size, mode_valid; struct drm_mode_modeinfo mode;
};
struct drm_mode_fb_cmd {
    uint32_t fb_id,width,height,pitch,bpp,depth,handle;
};
struct drm_mode_crtc_page_flip {
    uint32_t crtc_id, fb_id, flags, reserved;
    uint64_t user_data;
};

#define DRM_IOCTL_MODE_GETRESOURCES  DRM_IOWR(0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_SETCRTC       DRM_IOWR(0xA2, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_GETCONNECTOR  DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define DRM_IOCTL_MODE_ADDFB         DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_RMFB          DRM_IOWR(0xAF, uint32_t)
#define DRM_IOCTL_MODE_PAGE_FLIP     DRM_IOWR(0xB0, struct drm_mode_crtc_page_flip)
#define DRM_IOCTL_MODE_CREATE_DUMB   DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMB      DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_MODE_DESTROY_DUMB  DRM_IOWR(0xB4, struct drm_mode_destroy_dumb)

/* ---- backlight: MTK uses the LED class, not /sys/class/backlight ---- */
#define BL_PATH   "/sys/class/leds/lcd-backlight/brightness"
#define BL_MAX    2047   /* measured hardware ceiling */
#define BL_MIN    1      /* 0 means fully dark, never used by the UI */

#define NFRAME    2
#define MAX_CMDS  512

static int   g_fd = -1;
static int   g_w = 0, g_h = 0, g_pitch = 0;
static uint32_t g_crtc = 0, g_conn = 0;
static uint32_t g_fbid[NFRAME], g_handle[NFRAME];
static uint32_t *g_buf[NFRAME];
static uint64_t g_dsize = 0;
static int   g_cur = 0;      /* frame we draw into */
static int   g_scan = 0;     /* frame the CRTC is currently scanning */
static int   g_have2 = 0;    /* two frames available */
static int   g_pflip_ok = 0;
static volatile int g_running = 1;

/* dirty rect */
static int g_dx0, g_dy0, g_dx1, g_dy1;
static int g_dirty = 0;

/* command queue */
static char *g_cmds[MAX_CMDS];
static int   g_qh = 0, g_qt = 0, g_qn = 0;
static pthread_mutex_t g_qlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_qcv   = PTHREAD_COND_INITIALIZER;

static int  g_bl_ok = -1;
static int  g_bl_cur = 0;

static const unsigned char font[128][8] = {
    ['0']={0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0},['1']={0x0C,0x1C,0x0C,0x0C,0x0C,0x0C,0x3F,0},
    ['2']={0x3E,0x63,0x03,0x1E,0x30,0x60,0x7F,0},['3']={0x3E,0x63,0x03,0x1E,0x03,0x63,0x3E,0},
    ['4']={0x06,0x0E,0x1E,0x36,0x66,0x7F,0x06,0},['5']={0x7F,0x60,0x7C,0x03,0x03,0x63,0x3E,0},
    ['6']={0x1E,0x30,0x60,0x7E,0x63,0x63,0x3E,0},['7']={0x7F,0x03,0x06,0x0C,0x18,0x18,0x18,0},
    ['8']={0x3E,0x63,0x63,0x3E,0x63,0x63,0x3E,0},['9']={0x3E,0x63,0x63,0x3F,0x03,0x06,0x3C,0},
    ['A']={0x1C,0x36,0x63,0x63,0x7F,0x63,0x63,0},['B']={0x7E,0x63,0x63,0x7E,0x63,0x63,0x7E,0},
    ['C']={0x3E,0x63,0x60,0x60,0x60,0x63,0x3E,0},['D']={0x7C,0x66,0x63,0x63,0x63,0x66,0x7C,0},
    ['E']={0x7F,0x60,0x60,0x7E,0x60,0x60,0x7F,0},['F']={0x7F,0x60,0x60,0x7E,0x60,0x60,0x60,0},
    ['G']={0x3E,0x63,0x60,0x6F,0x63,0x63,0x3E,0},['H']={0x63,0x63,0x63,0x7F,0x63,0x63,0x63,0},
    ['I']={0x3F,0x0C,0x0C,0x0C,0x0C,0x0C,0x3F,0},['J']={0x03,0x03,0x03,0x03,0x03,0x63,0x3E,0},
    ['K']={0x63,0x66,0x6C,0x78,0x6C,0x66,0x63,0},['L']={0x60,0x60,0x60,0x60,0x60,0x60,0x7F,0},
    ['M']={0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0},['N']={0x63,0x73,0x7B,0x6F,0x67,0x63,0x63,0},
    ['O']={0x3E,0x63,0x63,0x63,0x63,0x63,0x3E,0},['P']={0x7E,0x63,0x63,0x7E,0x60,0x60,0x60,0},
    ['Q']={0x3E,0x63,0x63,0x63,0x6B,0x66,0x3D,0},['R']={0x7E,0x63,0x63,0x7E,0x6C,0x66,0x63,0},
    ['S']={0x3E,0x63,0x60,0x3E,0x03,0x63,0x3E,0},['T']={0x7F,0x0C,0x0C,0x0C,0x0C,0x0C,0x0C,0},
    ['U']={0x63,0x63,0x63,0x63,0x63,0x63,0x3E,0},['V']={0x63,0x63,0x63,0x63,0x63,0x36,0x1C,0},
    ['W']={0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0},['X']={0x63,0x63,0x36,0x1C,0x36,0x63,0x63,0},
    ['Y']={0x63,0x63,0x36,0x1C,0x0C,0x0C,0x0C,0},['Z']={0x7F,0x03,0x06,0x0C,0x18,0x30,0x7F,0},
    ['a']={0x00,0x00,0x3E,0x03,0x3F,0x63,0x3F,0},['b']={0x60,0x60,0x7E,0x63,0x63,0x63,0x7E,0},
    ['c']={0x00,0x00,0x3E,0x60,0x60,0x63,0x3E,0},['d']={0x03,0x03,0x3F,0x63,0x63,0x63,0x3F,0},
    ['e']={0x00,0x00,0x3E,0x63,0x7F,0x60,0x3E,0},['f']={0x1C,0x36,0x30,0x7C,0x30,0x30,0x30,0},
    ['g']={0x00,0x3F,0x63,0x63,0x3F,0x03,0x3E,0},['h']={0x60,0x60,0x7E,0x63,0x63,0x63,0x63,0},
    ['i']={0x0C,0x00,0x1C,0x0C,0x0C,0x0C,0x3F,0},['j']={0x06,0x00,0x06,0x06,0x06,0x66,0x3C,0},
    ['k']={0x60,0x63,0x66,0x6C,0x78,0x6C,0x63,0},['l']={0x1C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3F,0},
    ['m']={0x00,0x00,0x66,0x7F,0x6B,0x63,0x63,0},['n']={0x00,0x00,0x7E,0x63,0x63,0x63,0x63,0},
    ['o']={0x00,0x00,0x3E,0x63,0x63,0x63,0x3E,0},['p']={0x00,0x7E,0x63,0x63,0x7E,0x60,0x60,0},
    ['q']={0x00,0x3F,0x63,0x63,0x3F,0x03,0x03,0},['r']={0x00,0x00,0x5C,0x76,0x60,0x60,0x60,0},
    ['s']={0x00,0x00,0x3E,0x60,0x3E,0x03,0x7E,0},['t']={0x30,0x30,0x7C,0x30,0x30,0x33,0x1E,0},
    ['u']={0x00,0x00,0x63,0x63,0x63,0x63,0x3F,0},['v']={0x00,0x00,0x63,0x63,0x63,0x36,0x1C,0},
    ['w']={0x00,0x00,0x63,0x63,0x6B,0x7F,0x36,0},['x']={0x00,0x00,0x63,0x36,0x1C,0x36,0x63,0},
    ['y']={0x00,0x63,0x63,0x3F,0x03,0x3E,0x00,0},['z']={0x00,0x00,0x7F,0x06,0x0C,0x18,0x7F,0},
    [' ']={0,0,0,0,0,0,0,0},['.']={0,0,0,0,0,0x18,0x18,0},[':']={0,0x18,0x18,0,0x18,0x18,0,0},
    ['/']={0,0x03,0x06,0x0C,0x18,0x30,0x60,0},['-']={0,0,0,0x3E,0,0,0,0},['=']={0,0x3E,0,0x3E,0,0,0,0},
    ['!']={0x0C,0x0C,0x0C,0x0C,0x0C,0,0x0C,0},['?']={0x3E,0x63,0x03,0x06,0x0C,0,0x0C,0},
    ['(']={0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0},[')']={0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0},
    ['_']={0,0,0,0,0,0,0,0x7F},[',']={0,0,0,0,0x18,0x18,0x30,0},['\'']={0x18,0x18,0,0,0,0,0,0},
    ['[']={0x3E,0x30,0x30,0x30,0x30,0x30,0x3E,0},[']']={0x3E,0x06,0x06,0x06,0x06,0x06,0x3E,0},
    ['+']={0,0x0C,0x0C,0x3F,0x0C,0x0C,0,0},['%']={0x63,0x66,0x0C,0x18,0x30,0x66,0x63,0},
};

static inline void mark_dirty(int x, int y) {
    if (x < g_dx0) g_dx0 = x;
    if (y < g_dy0) g_dy0 = y;
    if (x > g_dx1) g_dx1 = x;
    if (y > g_dy1) g_dy1 = y;
    g_dirty = 1;
}

static inline void putpx(int x, int y, uint32_t c) {
    if (!g_buf[g_cur]) return;
    if (x < 0 || x >= g_w || y < 0 || y >= g_h) return;
    g_buf[g_cur][(size_t)y * (g_pitch / 4) + x] = c;
    mark_dirty(x, y);
}


static void draw_char(int x, int y, char ch, uint32_t color, int scale) {
    unsigned char u = (unsigned char)ch;
    if (u >= 128) u = '?';
    for (int row = 0; row < 8; row++) {
        unsigned char bits = font[u][row];
        for (int col = 0; col < 8; col++) {
            if (bits & (0x80 >> col)) {
                for (int dy = 0; dy < scale; dy++)
                    for (int dx = 0; dx < scale; dx++)
                        putpx(x + col*scale + dx, y + row*scale + dy, color);
            }
        }
    }
}

static void draw_text(int x, int y, const char *s, uint32_t color, int scale) {
    for (; *s; s++) { draw_char(x, y, *s, color, scale); x += 8 * scale; }
}

static void fill_rect(int x, int y, int w, int h, uint32_t color) {
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w; if (x1 > g_w) x1 = g_w;
    int y1 = y + h; if (y1 > g_h) y1 = g_h;
    if (x1 <= x0 || y1 <= y0 || !g_buf[g_cur]) return;
    uint32_t *base = g_buf[g_cur];
    int W = g_pitch / 4;
    for (int j = y0; j < y1; j++) {
        uint32_t *row = base + (size_t)j * W;
        for (int i = x0; i < x1; i++) row[i] = color;
    }
    mark_dirty(x0, y0); mark_dirty(x1 - 1, y1 - 1);
}

static void clear_screen(uint32_t color) { fill_rect(0, 0, g_w, g_h, color); }

static void dirty_reset(void) {
    g_dx0 = g_w; g_dy0 = g_h; g_dx1 = 0; g_dy1 = 0; g_dirty = 0;
}

static void copy_region(int dst, int src, int x, int y, int w, int h) {
    if (dst == src || !g_buf[dst] || !g_buf[src]) return;
    int W = g_pitch / 4;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w; if (x1 > g_w) x1 = g_w;
    int y1 = y + h; if (y1 > g_h) y1 = g_h;
    if (x1 <= x0 || y1 <= y0) return;
    for (int j = y0; j < y1; j++) {
        size_t off = (size_t)j * W + x0;
        memcpy(g_buf[dst] + off, g_buf[src] + off, (size_t)(x1 - x0) * 4);
    }
}

static int dumb_alloc(uint32_t *handle, uint32_t *fbid, uint32_t **buf) {
    struct drm_mode_create_dumb cr;
    memset(&cr, 0, sizeof(cr));
    cr.width = g_w; cr.height = g_h; cr.bpp = 32;
    if (ioctl(g_fd, DRM_IOCTL_MODE_CREATE_DUMB, &cr) < 0) return -1;
    g_dsize = cr.size;
    if (!g_pitch) g_pitch = cr.pitch;

    struct drm_mode_fb_cmd fb;
    memset(&fb, 0, sizeof(fb));
    fb.width = g_w; fb.height = g_h; fb.pitch = cr.pitch;
    fb.bpp = 32; fb.depth = 24; fb.handle = cr.handle;
    if (ioctl(g_fd, DRM_IOCTL_MODE_ADDFB, &fb) < 0) return -1;

    struct drm_mode_map_dumb mr;
    memset(&mr, 0, sizeof(mr));
    mr.handle = cr.handle;
    if (ioctl(g_fd, DRM_IOCTL_MODE_MAP_DUMB, &mr) < 0) return -1;

    void *p = mmap(0, cr.size, PROT_READ|PROT_WRITE, MAP_SHARED, g_fd, mr.offset);
    if (p == MAP_FAILED) return -1;

    *handle = cr.handle; *fbid = fb.fb_id; *buf = (uint32_t *)p;
    return 0;
}

static void bl_set(int v);

/* Read the current backlight level and CLAMP it.
 * The LED node accepts values above the useful range (writing 4095 works but
 * 2048..4095 is indistinguishable from 2047), so a leftover value from manual
 * poking would otherwise make the UI report "4095 / 2047" and draw a bar
 * twice as wide as the track. Clamp on the way in, and if the stored value is
 * out of range, write the sanitized one back. */
static int bl_probe(void) {
    int fd = open(BL_PATH, O_RDONLY);
    if (fd < 0) { g_bl_ok = 0; return 0; }
    char b[32] = {0};
    int raw = -1;
    if (read(fd, b, sizeof(b) - 1) > 0) raw = atoi(b);
    close(fd);
    g_bl_ok = 1;

    if (raw < 0) raw = BL_MAX;
    if (raw > BL_MAX) {
        /* Out of the useful range: normalize the hardware to the ceiling. */
        bl_set(BL_MAX);
        return 1;
    }
    g_bl_cur = raw < BL_MIN ? BL_MIN : raw;
    return 1;
}

static void bl_set(int v) {
    if (g_bl_ok < 0) { /* avoid recursion: probe first, then continue */
        int fd = open(BL_PATH, O_RDONLY);
        g_bl_ok = (fd >= 0) ? 1 : 0;
        if (fd >= 0) close(fd);
    }
    if (g_bl_ok <= 0) return;
    if (v < BL_MIN) v = BL_MIN;
    if (v > BL_MAX) v = BL_MAX;
    int fd = open(BL_PATH, O_WRONLY);
    if (fd < 0) return;
    char b[16];
    int n = snprintf(b, sizeof(b), "%d", v);
    if (write(fd, b, n) != n) { close(fd); return; }
    close(fd);
    g_bl_cur = v;
}

static void diag_dump(void);

/* ---- command execution ---- */
static void exec_cmd(const char *cmd) {
    char op[32] = {0};
    int x, y, w, h; unsigned int color;

    if (sscanf(cmd, "%31s", op) != 1) return;

    if (strcmp(op, "clear") == 0 || strcmp(op, "fill") == 0) {
        unsigned int c = 0x101820;
        if (sscanf(cmd, "clear %x", &c) != 1) sscanf(cmd, "fill %x", &c);
        clear_screen(c | 0xFF000000u);
    } else if (strcmp(op, "rect") == 0 || strcmp(op, "line") == 0) {
        if (sscanf(cmd, "rect %d %d %d %d %x", &x, &y, &w, &h, &color) == 5)
            fill_rect(x, y, w, h, color | 0xFF000000u);
    } else if (strcmp(op, "frame") == 0) {
        int t; unsigned int col;
        if (sscanf(cmd, "frame %d %d %d %d %d %x", &x, &y, &w, &h, &t, &col) == 6) {
            if (t < 1) t = 1;
            col |= 0xFF000000u;
            fill_rect(x, y, w, t, col);
            fill_rect(x, y + h - t, w, t, col);
            fill_rect(x, y, t, h, col);
            fill_rect(x + w - t, y, t, h, col);
        }
    } else if (strcmp(op, "text") == 0) {
        /* text X Y SCALE [COLOR] TEXT
         * The color is optional. Never let sscanf(%x) see the text first:
         * it would happily consume "RMX2111" as hex. Split tokens by hand. */
        char buf[256];
        snprintf(buf, sizeof(buf), "%s", cmd);
        char *p = buf + 4;
        int v[4] = {0};
        char *tok[4] = {0};
        int tk = 0;
        for (; tk < 4; tk++) {
            while (*p == ' ') p++;
            if (!*p) break;
            tok[tk] = p;
            char *e = strchr(p, ' ');
            if (!e) { v[tk] = -1; break; }
            *e = 0;
            p = e + 1;
            v[tk] = atoi(tok[tk]);
        }
        int has_color = 0;
        unsigned int col = 0xFFFFFF;
        if (tk >= 4 && tok[3]) {
            const char *t = tok[3];
            int hexlen = 0, hexok = 1;
            for (const char *q = t; *q; q++) {
                if ((*q>='0'&&*q<='9')||(*q>='a'&&*q<='f')||(*q>='A'&&*q<='F')) hexlen++;
                else { hexok = 0; break; }
            }
            if (hexok && hexlen == 6) { col = (unsigned int)strtoul(t, NULL, 16); has_color = 1; }
        }
        char *text = p;
        if (!has_color && tk >= 4 && tok[3]) text = tok[3];
        while (*text == ' ') text++;

        int ts = v[2];
        if (ts <= 0) ts = 3;
        if (v[0] >= 0 && v[1] >= 0) {
            int maxch = (g_w - v[0]) / (8 * ts);
            if (maxch < 1) maxch = 1;
            if ((int)strlen(text) > maxch) text[maxch] = 0;
            draw_text(v[0], v[1], text, col | 0xFF000000u, ts);
        }
    } else if (strcmp(op, "seek") == 0) {
        /* Pre-load the area the client is about to repaint from the scan
         * buffer, so a partial repaint never leaves stale pixels behind. */
        if (sscanf(cmd, "seek %d %d %d %d", &x, &y, &w, &h) == 4 && g_have2 && g_cur != g_scan)
            copy_region(g_cur, g_scan, x, y, w, h);
    } else if (strcmp(op, "bright") == 0) {
        int n = 0;
        if (sscanf(cmd, "bright %d", &n) == 1) bl_set(n);
    } else if (strcmp(op, "diag") == 0) {
        diag_dump();
    } else if (strcmp(op, "quit") == 0) {
        g_running = 0;
    }
}

static void q_push(const char *line) {
    while (*line == ' ') line++;
    size_t L = strlen(line);
    while (L && (line[L-1] == '\n' || line[L-1] == '\r' || line[L-1] == ' ')) L--;
    if (L == 0) return;
    char *s = strndup(line, L);
    if (!s) return;
    pthread_mutex_lock(&g_qlock);
    if (g_qn >= MAX_CMDS) {
        free(g_cmds[g_qh]);
        g_qh = (g_qh + 1) % MAX_CMDS;
        g_qn--;
    }
    g_cmds[g_qt] = s;
    g_qt = (g_qt + 1) % MAX_CMDS;
    g_qn++;
    pthread_cond_signal(&g_qcv);
    pthread_mutex_unlock(&g_qlock);
}

/* Socket thread only receives and enqueues, it never touches pixels. */
/* One multiplexed accept loop for every client.
 *
 * The previous version accepted a single connection and then blocked in
 * read() until that peer hung up. Clients that keep a long-lived connection
 * (panel, statusd) therefore occupied the only service thread forever, and
 * every later client -- kmsctl included -- sat in the listen backlog and was
 * never served. That is why "draw a magenta rect" appeared to do nothing
 * while the already-connected panel kept working.
 *
 * Now we poll the listener plus all live clients, and each client has its own
 * line buffer, so partial writes from one client cannot corrupt another.
 */
#define MAX_CLIENTS 16
#define CLI_BUF     2048

struct client {
    int  fd;
    char buf[CLI_BUF];
    int  len;
};

static void cli_feed(struct client *c, const char *data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char ch = data[i];
        if (ch == '\n') {
            c->buf[c->len] = 0;
            q_push(c->buf);
            c->len = 0;
        } else if (c->len >= CLI_BUF - 1) {
            c->buf[c->len] = 0;
            q_push(c->buf);
            c->len = 0;
        } else {
            c->buf[c->len++] = ch;
        }
    }
}

static void *socket_thread(void *arg) {
    (void)arg;
    unlink("/tmp/kms.sock");

    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) return NULL;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, "/tmp/kms.sock", sizeof(addr.sun_path) - 1);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(srv); return NULL; }
    chmod("/tmp/kms.sock", 0666);
    listen(srv, 32);

    struct client cli[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) { cli[i].fd = -1; cli[i].len = 0; }

    while (g_running) {
        struct pollfd pf[MAX_CLIENTS + 1];
        int slot[MAX_CLIENTS + 1];
        int nf = 1;
        pf[0].fd = srv; pf[0].events = POLLIN; pf[0].revents = 0;
        slot[0] = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (cli[i].fd < 0) continue;
            pf[nf].fd = cli[i].fd; pf[nf].events = POLLIN; pf[nf].revents = 0;
            slot[nf] = i;
            nf++;
        }

        int rc = poll(pf, (nfds_t)nf, 200);
        if (rc <= 0) continue;

        /* 新连接 */
        if (pf[0].revents & POLLIN) {
            for (;;) {
                int c = accept(srv, NULL, NULL);
                if (c < 0) break;
                int placed = 0;
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (cli[i].fd < 0) {
                        cli[i].fd = c; cli[i].len = 0; placed = 1; break;
                    }
                }
                if (!placed) { close(c); }
            }
        }

        /* 已有连接的数据 */
        for (int k = 1; k < nf; k++) {
            if (!(pf[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            struct client *c = &cli[slot[k]];
            char buf[1024];
            ssize_t n = read(c->fd, buf, sizeof(buf));
            if (n > 0) {
                cli_feed(c, buf, (size_t)n);
            } else {
                /* EOF 或错误：推送残留的半行，然后关闭槽位 */
                if (c->len > 0) { c->buf[c->len] = 0; q_push(c->buf); c->len = 0; }
                close(c->fd);
                c->fd = -1;
            }
        }
    }

    for (int i = 0; i < MAX_CLIENTS; i++)
        if (cli[i].fd >= 0) close(cli[i].fd);
    close(srv);
    unlink("/tmp/kms.sock");
    return NULL;
}

/* Copy the dirty rect into the scan buffer, then try a page flip. */
static void present(void) {
    if (!g_dirty) return;
    if (!g_have2) { dirty_reset(); return; }

    copy_region(g_scan, g_cur, g_dx0, g_dy0, g_dx1 - g_dx0 + 1, g_dy1 - g_dy0 + 1);
    dirty_reset();

    struct drm_mode_crtc_page_flip pf;
    memset(&pf, 0, sizeof(pf));
    pf.crtc_id = g_crtc;
    pf.fb_id = g_fbid[g_cur];
    if (ioctl(g_fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) == 0) {
        if (!g_pflip_ok) { g_pflip_ok = 1; fprintf(stderr, "kms: page flip enabled\n"); }
        int nxt = 1 - g_cur;
        copy_region(nxt, g_cur, 0, 0, g_w, g_h);   /* keep the spare frame in sync */
        g_scan = g_cur;
        g_cur = nxt;
    } else {
        if (g_pflip_ok) {
            g_pflip_ok = 0;
            fprintf(stderr, "kms: page flip lost (%s), drawing in scan buffer\n", strerror(errno));
        }
        g_cur = g_scan;
    }
}

/* ---- 自检诊断 ----
 * Read back what the hardware is actually scanning. If the status bar area is
 * not what we drew, the problem is upstream of DRM (nobody sent the commands,
 * or the send failed); if it is what we drew, the problem is DRM itself.
 * Usage: kmsctl diag            (sends "diag" to kms-display)
 */
static void diag_dump(void) {
    int W = g_pitch / 4;
    const uint32_t *fb = g_buf[g_scan];

    fprintf(stderr, "kms: DIAG frames cur=%d scan=%d have2=%d pflip=%d w=%d h=%d pitch=%d\n",
            g_cur, g_scan, g_have2, g_pflip_ok, g_w, g_h, g_pitch);
    if (!fb) return;

    /* 状态栏 4 个采样点（y=2100 / 2200 / 2300 / 2360） */
    const int ys[] = { 2100, 2200, 2300, 2360 };
    const char *nm[] = { "cpu/mem", "temp/up", "net/clock", "proc" };
    for (int i = 0; i < 4; i++) {
        int y = ys[i];
        if (y >= g_h) break;
        fprintf(stderr, "kms: DIAG y=%d %s : x=70 %06X  x=400 %06X  x=780 %06X\n",
                y, nm[i], fb[(size_t)y * W + 70] & 0xFFFFFFu,
                fb[(size_t)y * W + 400] & 0xFFFFFFu,
                fb[(size_t)y * W + 780] & 0xFFFFFFu);
    }
    /* 与 panel 的版面做对照：按钮区应该不是背景色 */
    fprintf(stderr, "kms: DIAG y=300 (buttons) x=70 %06X\n", fb[(size_t)300 * W + 70] & 0xFFFFFFu);
}

static void *main_loop(void *arg) {
    (void)arg;
    while (g_running) {
        char *batch[64];
        int nb = 0;

        pthread_mutex_lock(&g_qlock);
        if (g_qn == 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 16000000L;      /* batch up to 16ms to cut commits */
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&g_qcv, &g_qlock, &ts);
        }
        while (g_qn > 0 && nb < 64) {
            batch[nb++] = g_cmds[g_qh];
            g_qh = (g_qh + 1) % MAX_CMDS;
            g_qn--;
        }
        pthread_mutex_unlock(&g_qlock);

        if (nb == 0) continue;

        for (int i = 0; i < nb; i++) exec_cmd(batch[i]);
        present();
        for (int i = 0; i < nb; i++) free(batch[i]);
    }
    return NULL;
}

static void show_welcome(void) {
    clear_screen(0xFF101820);
    fill_rect(0, 0, g_w, 8, 0xFF2196F3);
    draw_text(60, 120, "RMX2111", 0xFFFFFFFF, 6);
    draw_text(60, 190, "SD-BOOT", 0xFF2196F3, 6);
    fill_rect(60, 270, g_w - 120, 3, 0xFF2196F3);
    draw_text(60, 320, "Alpine Linux 3.20", 0xFFB0BEC5, 4);
    draw_text(60, 370, "Kernel 4.14.186", 0xFFB0BEC5, 4);
    draw_text(60, 420, "8 Cores", 0xFFB0BEC5, 4);
    draw_text(60, 520, "NET  192.168.42.2", 0xFF4CAF50, 3);
    draw_text(60, 560, "USB  ttyACM0", 0xFF4CAF50, 3);
    draw_text(60, 600, "DRM  card0", 0xFF4CAF50, 3);
    fill_rect(60, 680, g_w - 120, 2, 0xFF37474F);
    draw_text(60, 710, "Python 3.12.13 READY", 0xFFFFC107, 3);
    draw_text(60, 760, "Press keys on serial", 0xFF78909C, 3);
}

static int kms_init(void) {
    g_fd = open("/dev/dri/card0", O_RDWR);
    if (g_fd < 0) return -1;

    uint32_t crtcs[8], conns[8], encs[8], fbs[8];
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
    res.connector_id_ptr = (uint64_t)(uintptr_t)conns;
    res.encoder_id_ptr = (uint64_t)(uintptr_t)encs;
    res.fb_id_ptr = (uint64_t)(uintptr_t)fbs;
    res.count_crtcs = 8; res.count_connectors = 8;
    res.count_encoders = 8; res.count_fbs = 8;
    if (ioctl(g_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) goto fail;
    if (res.count_crtcs == 0 || res.count_connectors == 0) goto fail;

    struct drm_mode_modeinfo mode;
    memset(&mode, 0, sizeof(mode));
    int picked = -1;
    int n_conn = res.count_connectors > 8 ? 8 : (int)res.count_connectors;
    for (int i = 0; i < n_conn; i++) {
        struct drm_mode_modeinfo modes[32];
        uint32_t e2[8];
        struct drm_mode_get_connector c, c2;
        memset(&c, 0, sizeof(c));
        c.connector_id = conns[i];
        if (ioctl(g_fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0) continue;
        int nm = c.count_modes > 32 ? 32 : (int)c.count_modes;
        if (nm <= 0) continue;
        /* every pointer/count pair must be reset on the second call */
        memset(&c2, 0, sizeof(c2));
        c2.connector_id = conns[i];
        c2.modes_ptr = (uint64_t)(uintptr_t)modes;
        c2.count_modes = nm;
        c2.encoders_ptr = (uint64_t)(uintptr_t)e2;
        c2.count_encoders = c.count_encoders > 8 ? 8 : c.count_encoders;
        if (ioctl(g_fd, DRM_IOCTL_MODE_GETCONNECTOR, &c2) < 0) continue;
        /* MTK reports DSI connectors as disconnected even when usable,
         * so prefer a 1080-wide mode and ignore the connection field. */
        if (picked < 0 || modes[0].hdisplay == 1080) {
            picked = (int)conns[i];
            g_w = modes[0].hdisplay; g_h = modes[0].vdisplay;
            memcpy(&mode, &modes[0], sizeof(mode));
            if (modes[0].hdisplay == 1080) break;
        }
    }
    if (picked < 0 || g_w <= 0) goto fail;
    g_conn = (uint32_t)picked;
    g_crtc = crtcs[0];

    fprintf(stderr, "kms: conn=%u crtc=%u mode=%dx%d\n", g_conn, g_crtc, g_w, g_h);

    if (dumb_alloc(&g_handle[0], &g_fbid[0], &g_buf[0]) < 0) goto fail;
    if (dumb_alloc(&g_handle[1], &g_fbid[1], &g_buf[1]) == 0) g_have2 = 1;
    else fprintf(stderr, "kms: single buffer mode\n");

    g_cur = 0; g_scan = 0;
    dirty_reset();

    /* Fill before SETCRTC: the first scan must not show a blank buffer. */
    show_welcome();
    dirty_reset();

    struct drm_mode_crtc cr;
    memset(&cr, 0, sizeof(cr));
    cr.crtc_id = g_crtc; cr.fb_id = g_fbid[0];
    cr.set_connectors_ptr = (uint64_t)(uintptr_t)&g_conn;
    cr.count_connectors = 1;
    cr.mode_valid = 1;
    memcpy(&cr.mode, &mode, sizeof(mode));
    if (ioctl(g_fd, DRM_IOCTL_MODE_SETCRTC, &cr) < 0) {
        fprintf(stderr, "kms: SETCRTC failed: %s\n", strerror(errno));
        goto fail;
    }
    fprintf(stderr, "kms: SETCRTC OK\n");
    return 0;

fail:
    if (g_fd >= 0) { close(g_fd); g_fd = -1; }
    return -1;
}

static void sig_handler(int sig) { (void)sig; g_running = 0; }

int main(int argc, char **argv) {
    int daemon = 0, selftest = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--daemon")) daemon = 1;
        if (!strcmp(argv[i], "--selftest")) selftest = 1;
    }

    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGPIPE, SIG_IGN);

    if (kms_init() < 0) {
        fprintf(stderr, "kms-display: DRM init failed\n");
        return 1;
    }

    bl_probe();
    fprintf(stderr, "kms-display: %dx%d ready (backlight=%s bl=%d)\n",
            g_w, g_h, g_bl_ok > 0 ? "yes" : "no", g_bl_cur);

    if (selftest) {
        fprintf(stderr, "kms: SELFTEST OK, holding 3s\n");
        sleep(3);
        _exit(0);
    }

    if (daemon) {
        pid_t p = fork();
        if (p > 0) { printf("%d\n", p); return 0; }
        setsid();
    }

    pthread_t sth, mth;
    pthread_create(&sth, NULL, socket_thread, NULL);
    pthread_create(&mth, NULL, main_loop, NULL);

    while (g_running) pause();

    /* Hard rule: never RMFB / DESTROY_DUMB / SETCRTC(fb_id = 0).
     * Exiting means the panel goes dark; only a reboot brings it back. */
    fprintf(stderr, "kms: exit (screen goes dark; reboot to recover)\n");
    _exit(0);
}
