/*
 * kms-display -- RMX2111 常驻显示引擎（v1：已验证版本）
 *
 * 直接写扫描中的 dumb buffer，一条命令立即生效。
 * 通过 Unix socket /tmp/kms.sock 接受其他进程的绘制命令。
 *
 * 铁律：接管 CRTC 后绝不 RMFB / DESTROY_DUMB / SETCRTC(fb_id=0)。
 *       退出即意味着屏幕变黑，只能整机重启恢复。
 *
 * 命令（一行一条）：
 *   rect X Y W H COLOR / frame X Y W H THICK COLOR / line X Y W H COLOR
 *   text X Y SCALE [COLOR] TEXT / clear COLOR / fill COLOR
 *   bright N            背光 1..2047（超出范围自动夹紧）
 *   quit                仅调试，退出后黑屏
 *
 * 用法：
 *   kms-display             前台运行
 *   kms-display --daemon    后台运行，打印 pid
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
#include <sys/time.h>
#include <pthread.h>

/* ---- TTF 渲染 ----
 * stb_truetype 是单头文件库，直接编进来，保持"零外部依赖的静态二进制"这个前提。
 * 只启用我们需要的部分，减少体积。 */
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_NO_MALLOC 0
#include "third_party/stb_truetype.h"

/* ---- DRM 定义 ---- */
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

#define DRM_IOCTL_MODE_GETRESOURCES  DRM_IOWR(0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_SETCRTC       DRM_IOWR(0xA2, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_GETCONNECTOR  DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define DRM_IOCTL_MODE_ADDFB         DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_RMFB          DRM_IOWR(0xAF, uint32_t)
#define DRM_IOCTL_MODE_CREATE_DUMB   DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMB      DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_MODE_DESTROY_DUMB  DRM_IOWR(0xB4, struct drm_mode_destroy_dumb)

/* ---- 背光 ----
 * MTK 走 LED 子系统，节点不是标准 /sys/class/backlight/。
 * 实测上限 2047：写入 2048..4095 不报错但亮度不再变化，所以要夹紧。 */
#define BL_PATH     "/sys/class/leds/lcd-backlight/brightness"
#define BL_MAX      2047
#define BL_MIN      1

/* ---- 状态 ---- */
static int   g_fd = -1;
static uint32_t *g_fb = NULL;
static int   g_w = 0, g_h = 0, g_pitch = 0;
static uint32_t g_crtc = 0, g_conn = 0;
static uint64_t g_dumb_size = 0;
static uint32_t g_dumb_handle = 0, g_fb_id = 0;
static volatile int g_running = 1;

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

/* ---- 绘制 ---- */
static inline void putpx(int x, int y, uint32_t c) {
    if (x < 0 || x >= g_w || y < 0 || y >= g_h) return;
    g_fb[(size_t)y * (g_pitch/4) + x] = c;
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
    /* 按行填充，不做逐像素的边界检查和地址重算。
     *
     * 原实现每像素都要走一遍 putpx()：
     *     4 次比较 + 1 次乘法 + 一次 g_pitch/4 除法
     * 亮度条一次填充是 920x120 = 110,400 像素，光这些开销就够呛。
     *
     * 现在：先裁剪矩形，然后每行一次 memset 式的写。
     * 一行的像素地址是连续的，用指针推进即可。 */
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_w) w = g_w - x;
    if (y + h > g_h) h = g_h - y;
    if (w <= 0 || h <= 0) return;

    int stride = g_pitch / 4;
    uint32_t *row = g_fb + (size_t)y * stride + x;
    for (int j = 0; j < h; j++) {
        /* 手写循环而不是 memset：颜色是 32 位，不是字节模式。
         * -O2 下编译器会向量化这段。 */
        for (int i = 0; i < w; i++) row[i] = color;
        row += stride;
    }
}

static void clear_screen(uint32_t color) {
    for (int y = 0; y < g_h; y++)
        for (int x = 0; x < g_w; x++)
            putpx(x, y, color);
}

/* ---- TTF 字体 ----
 * 字体文件从 rootfs 读入内存后常驻。找不到就退回 8x8 点阵，
 * 保证即使字体缺失也不会白屏。
 */
#define FONT_PATH   "/usr/share/fonts/DejaVuSans.ttf"
#define FONT_MAXSZ  (2 * 1024 * 1024)

static unsigned char *g_ttf = NULL;
static size_t   g_ttf_len = 0;
static stbtt_fontinfo g_font;
static float    g_font_scale = 0;      /* 0 = 不可用 */
static int      g_font_asc = 0, g_font_desc = 0, g_font_linegap = 0;

static int load_font(void) {
    int fd = open(FONT_PATH, O_RDONLY);
    if (fd < 0) return -1;
    g_ttf = malloc(FONT_MAXSZ);
    if (!g_ttf) { close(fd); return -1; }
    ssize_t n = read(fd, g_ttf, FONT_MAXSZ);
    close(fd);
    if (n <= 0) { free(g_ttf); g_ttf = NULL; return -1; }
    g_ttf_len = (size_t)n;

    if (!stbtt_InitFont(&g_font, g_ttf, stbtt_GetFontOffsetForIndex(g_ttf, 0))) {
        free(g_ttf); g_ttf = NULL; return -1;
    }
    /* 以 100px 为基准度量，实际绘制时按 px 缩放 */
    g_font_scale = stbtt_ScaleForPixelHeight(&g_font, 100);
    stbtt_GetFontVMetrics(&g_font, &g_font_asc, &g_font_desc, &g_font_linegap);
    return 0;
}

/* 在 (x,y) 画一行 TTF 文本，y 是文字顶端。返回实际宽度。 */
static int draw_text_ttf(int x, int y, const char *s, uint32_t color, int px) {
    if (!g_ttf || px < 4) return 0;
    float scale = stbtt_ScaleForPixelHeight(&g_font, (float)px);
    int asc = 0, desc = 0, lgap = 0;
    stbtt_GetFontVMetrics(&g_font, &asc, &desc, &lgap);
    int baseline = y + (int)(asc * scale);

    int pen = x;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int cp = *p++;
        /* 只处理 ASCII；UTF-8 多字节就跳过整串（面板目前只用英文） */
        if (cp >= 0x80) {
            while ((*p & 0xC0) == 0x80) p++;
            cp = '?';
        }
        int gx0, gy0, gx1, gy1;
        stbtt_GetCodepointBitmapBox(&g_font, cp, scale, scale, &gx0, &gy0, &gx1, &gy1);
        int w = gx1 - gx0, h = gy1 - gy0;

        if (w > 0 && h > 0) {
            unsigned char *bmp = malloc((size_t)w * h);
            if (bmp) {
                stbtt_MakeCodepointBitmap(&g_font, bmp, w, h, w, scale, scale, cp);
                for (int j = 0; j < h; j++) {
                    for (int i = 0; i < w; i++) {
                        unsigned int a = bmp[j * w + i];
                        if (!a) continue;
                        /* 简单的 alpha 混合：a/255 与底色混合 */
                        int px_x = pen + gx0 + i;
                        int px_y = baseline + gy0 + j;
                        if (px_x < 0 || px_x >= g_w || px_y < 0 || px_y >= g_h) continue;
                        uint32_t *dst = &g_fb[(size_t)px_y * (g_pitch/4) + px_x];
                        uint32_t src = color;
                        unsigned int sr = (src >> 16) & 0xff, sg = (src >> 8) & 0xff, sb = src & 0xff;
                        unsigned int dr = (*dst >> 16) & 0xff, dg = (*dst >> 8) & 0xff, db = *dst & 0xff;
                        unsigned int r = (sr * a + dr * (255 - a)) / 255;
                        unsigned int g = (sg * a + dg * (255 - a)) / 255;
                        unsigned int b = (sb * a + db * (255 - a)) / 255;
                        *dst = 0xFF000000u | (r << 16) | (g << 8) | b;
                    }
                }
                free(bmp);
            }
        }
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&g_font, cp, &adv, &lsb);
        pen += (int)(adv * scale);
    }
    return pen - x;
}

/* 测量字符串宽度（像素） */
static int text_width_ttf(const char *s, int px) {
    if (!g_ttf) return 0;
    float scale = stbtt_ScaleForPixelHeight(&g_font, (float)px);
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int cp = *p++;
        if (cp >= 0x80) { while ((*p & 0xC0) == 0x80) p++; cp = '?'; }
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&g_font, cp, &adv, &lsb);
        w += (int)(adv * scale);
    }
    return w;
}

/* ---- 欢迎页 ---- */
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

/* ---- 背光写入 ---- */
static void bl_set(int v) {
    if (v < BL_MIN) v = BL_MIN;
    if (v > BL_MAX) v = BL_MAX;
    int fd = open(BL_PATH, O_WRONLY);
    if (fd < 0) {
        fprintf(stderr, "kms: bright: cannot open %s (%s)\n", BL_PATH, strerror(errno));
        return;
    }
    char b[16];
    int n = snprintf(b, sizeof(b), "%d", v);
    if (write(fd, b, n) != n) {
        fprintf(stderr, "kms: bright: write failed (%s)\n", strerror(errno));
        close(fd);
        return;
    }
    close(fd);
}

/* ---- 命令处理（同步绘制，立即生效）---- */
static void handle_cmd(const char *cmd) {
    char op[32] = {0};
    fprintf(stderr, "kms: cmd='%s'\n", cmd);
    int x, y, w, h; unsigned int color;

    if (sscanf(cmd, "%31s", op) != 1) return;

    if (strcmp(op, "clear") == 0) {
        unsigned int c = 0xFF000000;
        sscanf(cmd, "clear %x", &c);
        clear_screen(c | 0xFF000000);
    } else if (strcmp(op, "rect") == 0) {
        if (sscanf(cmd, "rect %d %d %d %d %x", &x, &y, &w, &h, &color) == 5)
            fill_rect(x, y, w, h, color | 0xFF000000);
    } else if (strcmp(op, "text") == 0) {
        /* 格式: text X Y SCALE [COLOR] TEXTHERE
         * 不能用 sscanf(...%x...%s) 一步解析，
         * 因为 %x 会把 "RMX2111" 吃掉一半导致文本错乱。 */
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
            if (tk < 3) v[tk] = atoi(tok[tk]);
        }
        int has_color = 0;
        unsigned int col = 0xFFFFFF;
        if (tok[3]) {
            const char *t = tok[3];
            int hexlen = 0, hexok = 1;
            for (const char *q = t; *q; q++) {
                if ((*q>='0'&&*q<='9')||(*q>='a'&&*q<='f')||(*q>='A'&&*q<='F')) hexlen++;
                else { hexok = 0; break; }
            }
            if (hexok && hexlen == 6) {
                col = (unsigned int)strtoul(t, NULL, 16);
                has_color = 1;
            }
        }
        char *text = p;
        if (!has_color && tok[3]) text = tok[3];
        while (*text == ' ') text++;

        int ts = v[2];
        if (ts <= 0) ts = 3;
        if (v[0] >= 0 && v[1] >= 0 && g_fb) {
            int maxch = (g_w - v[0]) / (8 * ts);
            if (maxch < 1) maxch = 1;
            if ((int)strlen(text) > maxch) text[maxch] = 0;
            draw_text(v[0], v[1], text, col | 0xFF000000u, ts);
        }
    } else if (strcmp(op, "frame") == 0) {
        int t; unsigned int col;
        if (sscanf(cmd, "frame %d %d %d %d %d %x", &x, &y, &w, &h, &t, &col) == 6) {
            col |= 0xFF000000u;
            fill_rect(x, y, w, t, col);
            fill_rect(x, y + h - t, w, t, col);
            fill_rect(x, y, t, h, col);
            fill_rect(x + w - t, y, t, h, col);
        }
    } else if (strcmp(op, "fill") == 0) {
        unsigned int col = 0x101820;
        sscanf(cmd, "fill %x", &col);
        clear_screen(col | 0xFF000000u);
    } else if (strcmp(op, "line") == 0) {
        unsigned int col;
        if (sscanf(cmd, "line %d %d %d %d %x", &x, &y, &w, &h, &col) == 5)
            fill_rect(x, y, w, h, col | 0xFF000000u);
    } else if (strcmp(op, "ttext") == 0) {
        /* ttext X Y PIXELSIZE [COLOR] TEXT
         *
         * 三个数值参数 + 可选颜色 + 文本，共 4 个 token 槽位。
         * 曾经只切 3 个 token 却用 tok[2] 判断颜色，于是 PIXELSIZE
         * 被当成颜色、文本起点也跟着错位，屏幕上只剩数字。 */
        char buf[512];
        snprintf(buf, sizeof(buf), "%s", cmd);
        char *p = buf + 5;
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
            if (tk < 3) v[tk] = atoi(tok[tk]);   /* 第 4 个是颜色或文本，不做 atoi */
        }
        int has_color = 0;
        unsigned int col = 0xFFFFFF;
        if (tok[3]) {                            /* 颜色只可能在 tok[3] */
            const char *t = tok[3];
            int hexlen = 0, hexok = 1;
            for (const char *q = t; *q; q++) {
                if ((*q>='0'&&*q<='9')||(*q>='a'&&*q<='f')||(*q>='A'&&*q<='F')) hexlen++;
                else { hexok = 0; break; }
            }
            if (hexok && hexlen == 6) {
                col = (unsigned int)strtoul(t, NULL, 16);
                has_color = 1;
            }
        }
        char *text = p;
        if (!has_color && tok[3]) text = tok[3];  /* 第 4 个不是颜色，它就是文本开头 */
        while (*text == ' ') text++;
        if (v[0] >= 0 && v[1] >= 0 && v[2] > 0 && g_ttf)
            draw_text_ttf(v[0], v[1], text, col | 0xFF000000u, v[2]);
    } else if (strcmp(op, "bright") == 0) {
        int n = 0;
        if (sscanf(cmd, "bright %d", &n) == 1) bl_set(n);
    } else if (strcmp(op, "quit") == 0) {
        g_running = 0;
    } else {
        /* 未知命令必须可见：v1 曾因静默丢弃 "bright" 让亮度功能完全无效，
         * 而面板日志和触摸日志都显示一切正常。 */
        fprintf(stderr, "kms: unknown cmd '%s'\n", op);
    }
}

/* ---- 共享内存帧缓冲直刷 (/tmp/kms-fb.sock + /dev/shm/kms_fb.raw) ----
 * 供 X11/Wayland 桥接进程把 1080x2400 XRGB8888 桌面画面高效刷入 g_fb：
 *   - 走独立 SOCK_DGRAM socket，零连接开销、空闲时 0% CPU
 *   - 完全不影响原有 /tmp/kms.sock 协议（panel / statusd / kmsctl 保持兼容）
 *   - 永不触碰 DRM CRTC/FB 生命周期，桌面崩溃或重启绝不会触发 MTK 黑屏
 */
#define KMS_FB_SOCK     "/tmp/kms-fb.sock"
#define KMS_FB_SHM_PATH "/dev/shm/kms_fb.raw"
#define KMS_FB_MAGIC    0x4B4D5342u /* "KMSB" */
#define KMS_FB_CMD_BLIT   0u
#define KMS_FB_CMD_DETACH 1u

struct kms_fb_msg {
    uint32_t magic;
    uint32_t cmd;
    int32_t  x;
    int32_t  y;
    int32_t  w;
    int32_t  h;
};

static void *fb_thread(void *arg) {
    (void)arg;
    unlink(KMS_FB_SOCK);

    int srv = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (srv < 0) {
        fprintf(stderr, "kms: fb_thread socket failed: %s\n", strerror(errno));
        return NULL;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, KMS_FB_SOCK, sizeof(addr.sun_path) - 1);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "kms: fb_thread bind failed: %s\n", strerror(errno));
        close(srv);
        return NULL;
    }
    chmod(KMS_FB_SOCK, 0666);

    int shm_fd = -1;
    uint32_t *shm_buf = NULL;
    size_t shm_size = 0;
    const size_t need_size = (size_t)g_w * (size_t)g_h * 4u;
    const int dst_stride = g_pitch / 4;

    while (g_running) {
        struct timeval tv = {1, 0};
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(srv, &fds);
        if (select(srv + 1, &fds, NULL, NULL, &tv) <= 0) continue;

        struct kms_fb_msg msg;
        ssize_t n = recv(srv, &msg, sizeof(msg), 0);
        if (n != (ssize_t)sizeof(msg) || msg.magic != KMS_FB_MAGIC) continue;

        if (msg.cmd == KMS_FB_CMD_DETACH) {
            if (shm_buf) { munmap(shm_buf, shm_size); shm_buf = NULL; shm_size = 0; }
            if (shm_fd >= 0) { close(shm_fd); shm_fd = -1; }
            fprintf(stderr, "kms: shm detached\n");
            continue;
        }

        if (msg.cmd != KMS_FB_CMD_BLIT || !g_fb) continue;

        if (!shm_buf) {
            shm_fd = open(KMS_FB_SHM_PATH, O_RDONLY);
            if (shm_fd < 0) continue;
            struct stat st;
            if (fstat(shm_fd, &st) < 0 || (size_t)st.st_size < need_size) {
                close(shm_fd);
                shm_fd = -1;
                continue;
            }
            void *p = mmap(NULL, need_size, PROT_READ, MAP_SHARED, shm_fd, 0);
            if (p == MAP_FAILED) {
                close(shm_fd);
                shm_fd = -1;
                continue;
            }
            shm_buf = (uint32_t *)p;
            shm_size = need_size;
            fprintf(stderr, "kms: shm attached (%s, %zu bytes)\n", KMS_FB_SHM_PATH, shm_size);
        }

        int x = msg.x, y = msg.y, w = msg.w, h = msg.h;
        if (w <= 0 || h <= 0) { x = 0; y = 0; w = g_w; h = g_h; }
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > g_w) w = g_w - x;
        if (y + h > g_h) h = g_h - y;
        if (w <= 0 || h <= 0) continue;

        if (x == 0 && w == g_w && dst_stride == g_w) {
            memcpy(g_fb + (size_t)y * g_w, shm_buf + (size_t)y * g_w, (size_t)h * g_w * 4u);
        } else {
            size_t row_bytes = (size_t)w * 4u;
            for (int row = y; row < y + h; row++) {
                memcpy(g_fb + (size_t)row * dst_stride + x,
                       shm_buf + (size_t)row * g_w + x,
                       row_bytes);
            }
        }
    }

    if (shm_buf) munmap(shm_buf, shm_size);
    if (shm_fd >= 0) close(shm_fd);
    close(srv);
    unlink(KMS_FB_SOCK);
    return NULL;
}

/* ---- socket 服务：一次服务一个连接 ---- */
static void *socket_thread(void *arg) {
    (void)arg;
    unlink("/tmp/kms.sock");

    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) return NULL;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, "/tmp/kms.sock", sizeof(addr.sun_path) - 1);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(srv); return NULL;
    }
    chmod("/tmp/kms.sock", 0666);
    listen(srv, 4);

    while (g_running) {
        struct timeval tv = {1, 0};
        fd_set fds;
        FD_ZERO(&fds); FD_SET(srv, &fds);
        if (select(srv + 1, &fds, NULL, NULL, &tv) <= 0) continue;

        int cli = accept(srv, NULL, NULL);
        if (cli < 0) continue;
        /* 不要在这里打印。每条连接一行日志，拖动时每秒几十行，
         * 而 rootfs 在 SD 卡的 loop 设备上，写完就是一次磁盘 IO。
         * 实测日志 20 分钟内涨到 279KB，直接拖慢交互。 */

        /* 一个连接里可以带多行命令（客户端批量绘制时用）。
         * 逐行执行，全部跑完再让本次连接结束 —— 不要在这里做累积提交，
         * 那需要引入"批次"概念，属于协议层改动，风险大。
         *
         * 注意：不能只 read 一次就当整包。unix socket 是流式的，
         * 大批量时可能分多次到达，所以循环读到 EOF。 */
        char buf[8192];
        size_t used = 0;
        for (;;) {
            ssize_t n = read(cli, buf + used, sizeof(buf) - 1 - used);
            if (n <= 0) break;
            used += (size_t)n;
            if (used >= sizeof(buf) - 1) break;   /* 防溢出：够了就停 */
        }
        buf[used] = 0;

        if (used > 0) {
            char *save = NULL;
            char *line = strtok_r(buf, "\n", &save);
            while (line) {
                if (*line) handle_cmd(line);
                line = strtok_r(NULL, "\n", &save);
            }
        }
        close(cli);
    }
    close(srv);
    unlink("/tmp/kms.sock");
    return NULL;
}

/* ---- DRM 初始化 ---- */
static int kms_init(void) {
    g_fd = open("/dev/dri/card0", O_RDWR);
    if (g_fd < 0) return -1;

    /* 两段式：先问数量，再取数组（与 v1 一致） */
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    if (ioctl(g_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) goto fail;

    uint32_t crtcs[8], conns[8], encs[8], fbs[8];
    memset(&res, 0, sizeof(res));
    res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
    res.connector_id_ptr = (uint64_t)(uintptr_t)conns;
    res.encoder_id_ptr = (uint64_t)(uintptr_t)encs;
    res.fb_id_ptr = (uint64_t)(uintptr_t)fbs;
    res.count_crtcs = 8; res.count_connectors = 8;
    res.count_encoders = 8; res.count_fbs = 8;
    if (ioctl(g_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) goto fail;

    struct drm_mode_modeinfo mode;
    memset(&mode, 0, sizeof(mode));
    int target = -1;
    uint32_t ctype = 0;
    int n_conn = res.count_connectors > 8 ? 8 : (int)res.count_connectors;
    for (int i = 0; i < n_conn; i++) {
        struct drm_mode_get_connector conn;
        memset(&conn, 0, sizeof(conn));
        conn.connector_id = conns[i];
        if (ioctl(g_fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) continue;
        if (conn.count_modes == 0) continue;

        struct drm_mode_modeinfo modes[4];
        uint32_t enc[8];
        struct drm_mode_get_connector c2;
        memset(&c2, 0, sizeof(c2));
        c2.connector_id = conns[i];
        c2.modes_ptr = (uint64_t)(uintptr_t)modes;
        c2.count_modes = conn.count_modes < 4 ? conn.count_modes : 4;
        c2.encoders_ptr = (uint64_t)(uintptr_t)enc;
        c2.count_encoders = conn.count_encoders > 8 ? 8 : conn.count_encoders;
        if (ioctl(g_fd, DRM_IOCTL_MODE_GETCONNECTOR, &c2) < 0) continue;
        if (c2.count_modes == 0) continue;

        /* v1：取第一个有 mode 的 connector。MTK 会把 DSI 报告成 disconnected，
         * 所以不能按 connection 字段筛选，只能看有没有 mode。 */
        target = (int)conns[i];
        ctype = c2.count_modes;
        g_w = c2.modes_ptr ? modes[0].hdisplay : 0;
        g_h = modes[0].vdisplay;
        memcpy(&mode, &modes[0], sizeof(mode));
        break;
    }
    if (target < 0 || g_w <= 0) goto fail;
    g_conn = (uint32_t)target;
    g_crtc = crtcs[0];
    fprintf(stderr, "kms: picked connector %u (type=%u) mode %ux%u\n",
            g_conn, ctype, g_w, g_h);

    /* 创建 dumb buffer */
    struct drm_mode_create_dumb creq;
    memset(&creq, 0, sizeof(creq));
    creq.width = g_w; creq.height = g_h; creq.bpp = 32;
    if (ioctl(g_fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) goto fail;
    g_dumb_handle = creq.handle;
    g_pitch = creq.pitch;
    g_dumb_size = creq.size;

    struct drm_mode_fb_cmd fbq;
    memset(&fbq, 0, sizeof(fbq));
    fbq.width = g_w; fbq.height = g_h; fbq.pitch = g_pitch;
    fbq.bpp = 32; fbq.depth = 24; fbq.handle = g_dumb_handle;
    if (ioctl(g_fd, DRM_IOCTL_MODE_ADDFB, &fbq) < 0) goto fail;
    g_fb_id = fbq.fb_id;

    struct drm_mode_map_dumb mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.handle = g_dumb_handle;
    if (ioctl(g_fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) goto fail;

    g_fb = mmap(0, g_dumb_size, PROT_READ|PROT_WRITE, MAP_SHARED, g_fd, mreq.offset);
    if (g_fb == MAP_FAILED) { g_fb = NULL; goto fail; }

    /* 关键：必须在 SETCRTC 之前填充显存 */
    show_welcome();

    fprintf(stderr, "kms: crtc=%u conn=%u fb=%u mode=%ux%u\n",
            g_crtc, g_conn, g_fb_id, g_w, g_h);

    struct drm_mode_crtc cr;
    memset(&cr, 0, sizeof(cr));
    cr.crtc_id = g_crtc; cr.fb_id = g_fb_id;
    cr.set_connectors_ptr = (uint64_t)(uintptr_t)&g_conn;
    cr.count_connectors = 1;
    cr.mode_valid = 1;
    memcpy(&cr.mode, &mode, sizeof(mode));
    if (ioctl(g_fd, DRM_IOCTL_MODE_SETCRTC, &cr) < 0) {
        fprintf(stderr, "kms: SETCRTC failed: %s (errno=%d)\n", strerror(errno), errno);
        munmap(g_fb, g_dumb_size);
        g_fb = NULL;
        ioctl(g_fd, DRM_IOCTL_MODE_RMFB, &g_fb_id);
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
    /* stderr 被 start-gui 重定向到文件时默认全缓冲，日志会滞后数秒，
     * 排查时容易误判成"命令没到"。改成行缓冲，日志实时可见。 */
    setvbuf(stderr, NULL, _IOLBF, 0);

    int daemon = (argc > 1 && strcmp(argv[1], "--daemon") == 0);

    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);

    if (kms_init() < 0) {
        fprintf(stderr, "kms-display: DRM init failed\n");
        return 1;
    }

    if (load_font() == 0)
        fprintf(stderr, "kms: TTF font loaded (%zu bytes)\n", g_ttf_len);
    else
        fprintf(stderr, "kms: TTF font unavailable (%s), ttext disabled\n", FONT_PATH);

    fprintf(stderr, "kms-display: %dx%d ready\n", g_w, g_h);

    if (daemon) {
        pid_t p = fork();
        if (p > 0) { printf("%d\n", p); return 0; }
        setsid();
    }

    pthread_t th, fb_th;
    pthread_create(&th, NULL, socket_thread, NULL);
    pthread_create(&fb_th, NULL, fb_thread, NULL);

    /* 主循环：保持 CRTC 不被回收 */
    while (g_running) pause();

    /* 注意：不删除 framebuffer，不关闭 CRTC */
    return 0;
}
