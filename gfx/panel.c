/*
 * panel —— RMX2111 触摸控制面板
 *
 * 在屏幕上画按钮网格，触摸点击执行对应功能并在下方显示结果。
 *
 * 依赖: kms-display 正在运行
 * 用法: panel
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <dirent.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <linux/input.h>

#define SOCK        "/tmp/kms.sock"
#define SCR_W       1080
#define SCR_H       2400

/* 颜色 (RRGGBB) */
#define C_BG        0x0D1117
#define C_TITLE_BG  0x1F6FEB
#define C_WHITE     0xFFFFFF
#define C_GRAY      0x8B949E
#define C_GREEN     0x3FB950
#define C_RED        0xF85149
#define C_YELLOW    0xD29922
#define C_BLUE      0x58A6FF
#define C_BTN_BG    0x161B22
#define C_BTN_HI    0x1F6FEB
#define C_BTN_BD    0x30363D

/* 按钮定义 */
struct btn {
    const char *label;
    int x, y, w, h;
    unsigned int accent;
    int id;
};

/* 3 列 x 3 行 + 第 4 行全宽 DESKTOP 入口按钮。
 * 列宽 = (SCR_W - 2*MARGIN - 2*GAP) / 3 = (1080 - 120 - 40) / 3 = 306
 * 起点 60，末端 60 + 3*306 + 2*20 = 1018，右侧留 62，与左侧对称性足够。
 * 4 行总范围: y = 156 .. 956，下方 44px 留白接 CONTENT_Y (1000)，不挤压内容区与状态栏。 */
#define BTN_MARGIN  60
#define BTN_GAP     20
#define BTN_W       306
#define BTN_FULL_W  (3 * BTN_W + 2 * BTN_GAP)   /* 958 */
#define BTN_H       190
#define BTN_DESK_H  170
#define BTN_R0_Y    156
#define BTN_ROW_GAP 20
#define BTN_COL(n)  (BTN_MARGIN + (n) * (BTN_W + BTN_GAP))
#define BTN_ROW(n)  (BTN_R0_Y + (n) * (BTN_H + BTN_ROW_GAP))

static struct btn g_btns[] = {
    { "SYSTEM",       BTN_COL(0), BTN_ROW(0), BTN_W,      BTN_H,      C_BLUE,   0 },
    { "NETWORK",      BTN_COL(1), BTN_ROW(0), BTN_W,      BTN_H,      C_GREEN,  1 },
    { "BATTERY",      BTN_COL(2), BTN_ROW(0), BTN_W,      BTN_H,      C_GREEN,  2 },
    { "UPTIME",       BTN_COL(0), BTN_ROW(1), BTN_W,      BTN_H,      C_YELLOW, 3 },
    { "MEMORY",       BTN_COL(1), BTN_ROW(1), BTN_W,      BTN_H,      C_YELLOW, 4 },
    { "TOUCH",        BTN_COL(2), BTN_ROW(1), BTN_W,      BTN_H,      C_BLUE,   5 },
    { "LOG",          BTN_COL(0), BTN_ROW(2), BTN_W,      BTN_H,      C_GRAY,   6 },
    { "DISPLAY",      BTN_COL(1), BTN_ROW(2), BTN_W,      BTN_H,      C_GREEN,  7 },
    { "WIFI",         BTN_COL(2), BTN_ROW(2), BTN_W,      BTN_H,      C_BLUE,   8 },
    { "XFCE DESKTOP", BTN_COL(0), BTN_ROW(3), BTN_FULL_W, BTN_DESK_H, C_GREEN,  9 },
};
#define NBTN ((int)(sizeof(g_btns)/sizeof(g_btns[0])))

#define CONTENT_Y   1000
#define CONTENT_H   1000     /* 1000..2000，下方 2060 起是状态栏 */

/* ---- 内容区栅格 ----
 * 内容区边框: x = CONTENT_X .. CONTENT_X + CONTENT_W - 1, 线宽 3
 * 所有元素都必须落在 [CONTENT_X + CONTENT_PAD, ... - CONTENT_PAD] 之内，
 * 坐标一律由这几个常量推导，避免手算出界（v2 曾把按钮算到 x=1080 屏外）。 */
#define CONTENT_X   40
#define CONTENT_W   (SCR_W - 2 * CONTENT_X)     /* 1000 */
#define CONTENT_PAD 40
#define INNER_X     (CONTENT_X + CONTENT_PAD)              /* 80 */
#define INNER_W     (CONTENT_W - 2 * CONTENT_PAD)          /* 920 */
#define INNER_R     (INNER_X + INNER_W)                    /* 1000，右内边距起点 */

/* 亮度页元素（相对内容区） */
#define BRI_TITLE_Y  (CONTENT_Y)
#define BRI_TITLE_H  90
#define BRI_VALUE_Y  (CONTENT_Y + 150)          /* 1150 */
#define BRI_BAR_Y    (CONTENT_Y + 280)          /* 1280 */
#define BRI_BAR_H    120
#define BRI_BTN_Y    (CONTENT_Y + 480)          /* 1480 */
#define BRI_BTN_H    130
#define BRI_BTN_GAP  40
#define BRI_BTN_W    ((INNER_W - 2 * BRI_BTN_GAP) / 3)   /* 280 */

/* Wi-Fi 页元素（相对内容区，全部落在 INNER_X..INNER_R 与 CONTENT_Y..2000 内） */
#define WIFI_BTN_Y    (CONTENT_Y + 300)                      /* 1300 */
#define WIFI_BTN_H    96
#define WIFI_BTN_GAP  30
#define WIFI_BTN_W    ((INNER_W - 2 * WIFI_BTN_GAP) / 3)     /* 286 */
#define WIFI_LIST_HDR (CONTENT_Y + 418)                      /* 1418 */
#define WIFI_LIST_Y   (CONTENT_Y + 460)                      /* 1460 */
#define WIFI_ROW_H    68
#define WIFI_ROW_GAP  10
#define WIFI_MAX_SHOW 6
#define WIFI_MSG_Y    (CONTENT_Y + 940)                      /* 1940 */

/* 桌面启动页元素（相对内容区，全部落在 INNER_X..INNER_R 与 CONTENT_Y..2000 内） */
#define DESK_OPT_Y    (CONTENT_Y + 320)                      /* 1320 */
#define DESK_OPT_H    150
#define DESK_OPT_GAP  30
#define DESK_OPT_W    ((INNER_W - DESK_OPT_GAP) / 2)         /* 445 */
#define DESK_GO_Y     (CONTENT_Y + 530)                      /* 1530 */
#define DESK_GO_H     160
#define DESK_MSG_Y    (CONTENT_Y + 900)                      /* 1900 */

/* 背光范围：实测硬件上限 2047（写入 2048..4095 不报错但亮度不再变化） */
#define BL_MAX       2047
#define BL_DIM       120
#define BL_MID       700

static int g_hover = -1;
static int g_run = 1;
static int g_page_bright;      /* 1 = 当前显示亮度页，用于条带命中 */
static int g_page_wifi;        /* 1 = 当前显示 Wi-Fi 页，用于按钮与热点列表命中 */
static int g_page_desktop;     /* 1 = 当前显示 XFCE 桌面启动页 */
static int g_desk_landscape;   /* 0 = 竖屏 1080x2400，1 = 横屏 2400x1080 */
static char g_desk_msg[96] = "Select orientation, then tap LAUNCH";
static int g_got_mt;           /* 1 = 已收到过 ABS_MT 坐标，ABS_X/Y 不再参与 */
static int g_dragging;         /* 1 = 正在拖动亮度条 */

static void tx_flush_page(void) {}   /* 占位：v1 为逐条发送，无需批量提交 */

/* ---- socket ---- */
static long long now_ms(void);   /* 定义在后面 */

/* ---- 批量发送 ----
 *
 * 每条命令一次 socket 连接的开销太大：拖动亮度条时 redraw_bar_only()
 * 要发 7 条命令，按 60fps 算是 420 次连接/秒，直接拖动就卡了。
 *
 * 这里攒一个缓冲区，batch_flush() 时一次性 write 出去。
 * 服务端按 \n 切分后逐条执行，功能等价。
 */
#define BATCH_MAX 8192
static char g_batch[BATCH_MAX];
static size_t g_batch_len;
static int g_batching;

static void batch_begin(void) {
    g_batch_len = 0;
    g_batch[0] = 0;
    g_batching = 1;
}

static void batch_flush(void) {
    if (!g_batching) return;
    g_batching = 0;
    if (g_batch_len == 0) return;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, SOCK, sizeof(a.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0)
        (void)write(fd, g_batch, g_batch_len);
    close(fd);

    g_batch_len = 0;
    g_batch[0] = 0;
}

static int send_cmd(const char *cmd) {
    if (g_batching) {
        size_t need = strlen(cmd) + 2;
        if (g_batch_len + need >= BATCH_MAX) batch_flush(), batch_begin();
        if (g_batch_len + need >= BATCH_MAX) return -1;   /* 单条就超了，放弃 */
        memcpy(g_batch + g_batch_len, cmd, strlen(cmd));
        g_batch_len += strlen(cmd);
        g_batch[g_batch_len++] = '\n';
        g_batch[g_batch_len] = 0;
        return 0;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, SOCK, sizeof(a.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { close(fd); return -1; }
    ssize_t n = write(fd, cmd, strlen(cmd));
    close(fd);
    return n > 0 ? 0 : -1;
}

static void cmd_rect(int x,int y,int w,int h,unsigned int c){
    char b[128]; snprintf(b,sizeof(b),"rect %d %d %d %d %06X",x,y,w,h,c); send_cmd(b);
}
static void cmd_frame(int x,int y,int w,int h,int t,unsigned int c){
    char b[128]; snprintf(b,sizeof(b),"frame %d %d %d %d %d %06X",x,y,w,h,t,c); send_cmd(b);
}
/* TTF 文字：缩放系数 s 表示"8*s 像素高的字"，与原 8x8 点阵布局兼容。
 * 例如 s=5 -> 40px，与原来 8x8 放大 5 倍的视觉高度一致。 */
static void cmd_text(int x,int y,int s,const char *txt,unsigned int c){
    char b[320];
    snprintf(b,sizeof(b),"ttext %d %d %d %06X %s",x,y,s*8,c & 0xFFFFFF,txt);
    send_cmd(b);
}

/* DejaVuSans 的 advance（stbtt_GetCodepointHMetrics 的原始单位）。
 * 换算成像素的关键：stbtt_ScaleForPixelHeight(px) 返回 px / (asc - desc)，
 * 这里 asc=1901, desc=-483，所以分母是 **2384**，不是 unitsPerEm(2048)。
 * 用 2048 会让所有文字宽度高估约 16%，居中随之偏左。 */
#define GLYPH_UNITS_PER_EM 2048        /* 仅作文档说明，实际换算用下面的分母 */
#define GLYPH_SCALE_DENOM  2384        /* asc - desc，取自 DejaVuSans 实测 */
static int glyph_units(unsigned char c) {
    switch (c) {
    case ' ': case '.': case ',': case ':': return 651;
    case '/': return 690;
    case '%': return 1726;
    case '-': return 739;
    case '0': return 1303; case '1': return 1303; case '2': return 1303;
    case '3': return 1303; case '4': return 1303; case '5': return 1303;
    case '6': return 1303; case '7': return 1303; case '8': return 1303;
    case '9': return 1303;
    case 'A': return 1401; case 'B': return 1405; case 'C': return 1430;
    case 'D': return 1577; case 'E': return 1294; case 'F': return 1178;
    case 'G': return 1587; case 'H': return 1540; case 'I': return 604;
    case 'J': return 604;  case 'K': return 1343; case 'L': return 1141;
    case 'M': return 1767; case 'N': return 1532; case 'O': return 1612;
    case 'P': return 1235; case 'Q': return 1612; case 'R': return 1423;
    case 'S': return 1300; case 'T': return 1251; case 'U': return 1493;
    case 'V': return 1401; case 'W': return 2025; case 'X': return 1401;
    case 'Y': return 1251; case 'Z': return 1401;
    case 'a': return 1255; case 'b': return 1300; case 'c': return 1126;
    case 'd': return 1300; case 'e': return 1260; case 'f': return 721;
    case 'g': return 1300; case 'h': return 1298; case 'i': return 569;
    case 'j': return 569;  case 'k': return 1186; case 'l': return 569;
    case 'm': return 1995; case 'n': return 1298; case 'o': return 1253;
    case 'p': return 1300; case 'q': return 1300; case 'r': return 842;
    case 's': return 1067; case 't': return 803;  case 'u': return 1298;
    case 'v': return 1212; case 'w': return 1675; case 'x': return 1212;
    case 'y': return 1212; case 'z': return 1075;
    default: return 1229;
    }
}

/* 文本宽度（px）。px_height 是字号（= 8*s）。 */
static int text_w(int s, const char *txt) {
    int px = s * 8;
    long long units = 0;
    for (const unsigned char *p = (const unsigned char *)txt; *p; p++)
        units += glyph_units(*p);
    /* 实测校准：DejaVuSans 的 advance 表比实际排版略宽约 3.5%
     * （总宽度实测/估算 = 0.965）。乘 965/1000 后，UI 全部字符串误差 <= 4px。 */
    return (int)(units * px * 965 / (GLYPH_SCALE_DENOM * 1000L));
}

/* ---- 绘制界面 ---- */
static void draw_title(void) {
    cmd_rect(0, 0, SCR_W, 120, C_TITLE_BG);
    cmd_text(50, 40, 1, "", C_WHITE);        /* 占位 */
    cmd_text(50, 30, 5, "RMX2111 PANEL", C_WHITE);
}

static void draw_button(struct btn *b, int hover) {
    unsigned int bg  = hover ? C_BTN_HI : C_BTN_BG;
    unsigned int bd  = hover ? C_WHITE  : C_BTN_BD;
    cmd_rect(b->x, b->y, b->w, b->h, bg);
    cmd_frame(b->x, b->y, b->w, b->h, 4, bd);
    /* 左侧强调色条 */
    cmd_rect(b->x, b->y, 10, b->h, b->accent);
    /* 标签：8x8 字模 × 5 = 40px 高，居中 */
    int tw = text_w(5, b->label);
    int tx = b->x + (b->w - tw) / 2;
    int ty = b->y + (b->h - 40) / 2;
    if (tx < b->x + 20) tx = b->x + 20;
    cmd_text(tx, ty, 5, b->label, C_WHITE);
}

static void draw_buttons(void) {
    /* 悬停高亮会在手指划过时每帧触发，同样批量化 */
    batch_begin();
    for (int i = 0; i < NBTN; i++)
        draw_button(&g_btns[i], i == g_hover);
    batch_flush();
}

/* 下方内容区 */
static void clear_content(void) {
    /* 只清内容区，不要覆盖底部状态栏（statusd 负责） */
    cmd_rect(0, CONTENT_Y, SCR_W, CONTENT_H + 40, C_BG);
    cmd_frame(40, CONTENT_Y, SCR_W - 80, CONTENT_H, 3, C_BTN_BD);
}

static void content_header(const char *s, unsigned int c) {
    cmd_rect(40, CONTENT_Y, SCR_W - 80, 90, c);
    cmd_text(70, CONTENT_Y + 25, 5, s, C_WHITE);
}

static void show_message(const char *title, const char *const *lines, int n) {
    /* 一整页一次发出去。原来 clear_content + header + 9 行文字是 13 次独立
     * 连接，每次都要经历 唤醒/调度/accept/read/close，实际延迟远超单次
     * 0.7ms 的测量值。批量化后是 1 次。 */
    batch_begin();

    clear_content();
    content_header(title, C_BTN_HI);
    for (int i = 0; i < n; i++) {
        /* 4 倍缩放：每字符 32px，(1080-160)/32 = 28 字符 */
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%.27s", lines[i]);
        cmd_text(80, CONTENT_Y + 140 + i * 70, 4, tmp, C_WHITE);
    }

    batch_flush();
}

/* ---- 功能实现 ---- */
static void do_system(void) {
    static char buf[8][128];
    const char *lines[8];
    int n = 0;

    FILE *f = fopen("/proc/version", "r");
    if (f) {
        if (fgets(buf[n], sizeof(buf[n]), f)) {
            /* 截断到合理长度 */
            char *p = strchr(buf[n], '\n'); if (p) *p = 0;
            lines[n] = buf[n]; n++;
        }
        fclose(f);
    }
    f = fopen("/proc/cpuinfo", "r");
    int cores = 0;
    if (f) {
        char l[256];
        while (fgets(l, sizeof(l), f)) if (!strncmp(l, "processor", 9)) cores++;
        fclose(f);
    }
    snprintf(buf[n], sizeof(buf[n]), "CPU cores: %d", cores);
    lines[n] = buf[n]; n++;

    f = fopen("/etc/os-release", "r");
    if (f) {
        char l[256];
        while (fgets(l, sizeof(l), f)) {
            if (!strncmp(l, "PRETTY_NAME=", 12)) {
                char *v = l + 12;
                v[strcspn(v, "\n")] = 0;
                if (*v == '"') { v++; char *q = strrchr(v, '"'); if (q) *q = 0; }
                snprintf(buf[n], sizeof(buf[n]), "%s", v);
                lines[n] = buf[n]; n++;
                break;
            }
        }
        fclose(f);
    }
    snprintf(buf[n], sizeof(buf[n]), "Alpine Linux");
    lines[n] = buf[n]; n++;

    show_message("SYSTEM INFO", lines, n);
}

static void do_network(void) {
    static char buf[8][64];
    const char *lines[8];
    int n = 0;

    /* 逐接口提取 IP，格式简洁 */
    FILE *f = popen("ip -4 -o addr show 2>/dev/null", "r");
    if (f) {
        char l[256];
        while (fgets(l, sizeof(l), f) && n < 6) {
            char dev[32] = {0}, ip[64] = {0};
            /* 格式: 2: eth0    inet 1.2.3.4/24 brd ... */
            char *colon = strchr(l, ':');
            if (!colon) continue;
            char *p = colon + 1;
            while (*p == ' ') p++;
            if (sscanf(p, "%31s inet %63s", dev, ip) == 2) {
                snprintf(buf[n], sizeof(buf[n]), "%s  %s", dev, ip);
                lines[n] = buf[n]; n++;
            }
        }
        pclose(f);
    }
    if (n == 0) {
        snprintf(buf[0], sizeof(buf[0]), "no IPv4 interface");
        lines[0] = buf[0]; n = 1;
    }

    /* 加 DNS 信息 */
    FILE *r = fopen("/etc/resolv.conf", "r");
    if (r && n < 7) {
        char l[128];
        while (fgets(l, sizeof(l), r) && n < 7) {
            if (!strncmp(l, "nameserver", 10)) {
                char *p = l + 10;
                while (*p == ' ' || *p == '\t') p++;
                p[strcspn(p, "\n")] = 0;
                snprintf(buf[n], sizeof(buf[n]), "DNS %s", p);
                lines[n] = buf[n]; n++;
                break;
            }
        }
        fclose(r);
    }

    show_message("NETWORK", lines, n);
}

static void do_uptime(void) {
    static char buf[6][128];
    const char *lines[6];
    int n = 0;

    FILE *f = fopen("/proc/uptime", "r");
    if (f) {
        double up = 0;
        if (fscanf(f, "%lf", &up) == 1) {
            int h = (int)(up / 3600), m = ((int)up % 3600) / 60, s = (int)up % 60;
            snprintf(buf[n], sizeof(buf[n]), "up %dh %dm %ds", h, m, s);
            lines[n] = buf[n]; n++;
        }
        fclose(f);
    }
    f = fopen("/proc/loadavg", "r");
    if (f) {
        float a,b,c;
        if (fscanf(f, "%f %f %f", &a,&b,&c) == 3) {
            snprintf(buf[n], sizeof(buf[n]), "load %.2f %.2f %.2f", a,b,c);
            lines[n] = buf[n]; n++;
        }
        fclose(f);
    }
    show_message("UPTIME / LOAD", lines, n);
}

static void do_memory(void) {
    static char buf[6][128];
    const char *lines[6];
    int n = 0;

    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char l[256];
        while (fgets(l, sizeof(l), f) && n < 4) {
            if (!strncmp(l, "MemTotal:", 9) || !strncmp(l, "MemAvailable:", 13) ||
                !strncmp(l, "MemFree:", 8) || !strncmp(l, "SwapTotal:", 10)) {
                l[strcspn(l, "\n")] = 0;
                snprintf(buf[n], sizeof(buf[n]), "%.*s", 110, l);
                lines[n] = buf[n]; n++;
            }
        }
        fclose(f);
    }
    show_message("MEMORY", lines, n);
}

static void do_touch(void) {
    static char buf[8][128];
    const char *lines[8];
    int n = 0;

    snprintf(buf[n], sizeof(buf[n]), "device: /dev/input/event2");
    lines[n] = buf[n]; n++;
    snprintf(buf[n], sizeof(buf[n]), "X range 0..1079");
    lines[n] = buf[n]; n++;
    snprintf(buf[n], sizeof(buf[n]), "Y range 0..2399");
    lines[n] = buf[n]; n++;
    snprintf(buf[n], sizeof(buf[n]), "touch is ACTIVE");
    lines[n] = buf[n]; n++;

    show_message("TOUCH STATUS", lines, n);
}

static void do_about(void) {
    static const char *lines[] = {
        "realme V5 / RMX2111",
        "MT6853 Dimensity 720",
        "Kernel 4.14.186",
        "Alpine Linux 3.20",
        "SD-Boot (UFS untouched)",
        "",
        "DRM  : card0 OK",
        "Touch: event2 OK",
    };
    show_message("ABOUT", lines, (int)(sizeof(lines)/sizeof(lines[0])));
}

/* ---- 亮度页 ----
 * 背光通过合成器的 bright 命令写入，合成器负责夹紧到 [1, BL_MAX]。
 * 这里只做 UI 与命中，不直接碰 sysfs。 */
static int g_bright = BL_MAX;

static void set_bright(int v) {
    if (v > BL_MAX) v = BL_MAX;
    if (v < 1) v = 1;
    g_bright = v;
    char b[64];
    snprintf(b, sizeof(b), "bright %d", v);
    send_cmd(b);
}

static void draw_bright(void) {
    batch_begin();          /* 8 条命令合成 1 次连接 */

    clear_content();
    content_header("DISPLAY  /  BRIGHTNESS", C_BTN_HI);

    char buf[64];
    int sc = 4, lh = 8 * sc;

    /* 当前值 */
    snprintf(buf, sizeof(buf), "Current  %d / %d", g_bright, BL_MAX);
    cmd_text(INNER_X, BRI_VALUE_Y, sc, buf, C_WHITE);

    /* 亮度轨：整宽 INNER_W，右端严格等于 INNER_R */
    cmd_rect(INNER_X, BRI_BAR_Y, INNER_W, BRI_BAR_H, C_BTN_BD);
    int fill = (int)((long long)INNER_W * g_bright / BL_MAX);
    if (fill > 0) cmd_rect(INNER_X, BRI_BAR_Y, fill, BRI_BAR_H, C_GREEN);
    cmd_frame(INNER_X, BRI_BAR_Y, INNER_W, BRI_BAR_H, 3, C_WHITE);

    /* 三档预设：等宽，由 BRI_BTN_W/GAP 推导，末端 = INNER_R */
    static const char *names[3] = { "DIM", "MID", "MAX" };
    for (int k = 0; k < 3; k++) {
        int bx = INNER_X + k * (BRI_BTN_W + BRI_BTN_GAP);
        cmd_rect(bx, BRI_BTN_Y, BRI_BTN_W, BRI_BTN_H, C_BTN_BG);
        cmd_frame(bx, BRI_BTN_Y, BRI_BTN_W, BRI_BTN_H, 3, C_BTN_BD);
        int tw = text_w(sc, names[k]);
        cmd_text(bx + (BRI_BTN_W - tw) / 2, BRI_BTN_Y + (BRI_BTN_H - lh) / 2,
                 sc, names[k], C_WHITE);
    }

    /* 提示 */
    cmd_text(INNER_X, BRI_BTN_Y + BRI_BTN_H + 40, 3,
             "Tap the bar or a preset", C_GRAY);

    batch_flush();
}

/* 亮度页内的条带命中；返回 1 表示已处理 */
/* 判断 (x,y) 是否落在亮度轨上 */
static int on_bright_bar(int x, int y) {
    return (y >= BRI_BAR_Y && y < BRI_BAR_Y + BRI_BAR_H &&
            x >= INNER_X && x < INNER_R);
}

/* 把轨上的 x 换算成亮度值 */
static int bright_x_to_value(int x) {
    int v = (int)((long long)(x - INNER_X) * BL_MAX / INNER_W);
    if (v < 1) v = 1;
    if (v > BL_MAX) v = BL_MAX;
    return v;
}

/* 只重绘亮度轨 + 当前值文字，不重绘整页。
 * 拖动时每帧都会调用，整页重绘在 SD 卡上会明显卡顿。 */
static void redraw_bar_only(void) {
    /* 7 条命令，全部攒起来一次发出。拖动手感和 socket 连接次数直接相关，
     * 这条路径每帧都会走。 */
    batch_begin();

    /* 轨道底 */
    cmd_rect(INNER_X, BRI_BAR_Y, INNER_W, BRI_BAR_H, C_BTN_BD);
    int fill = (int)((long long)INNER_W * g_bright / BL_MAX);
    if (fill > 0) cmd_rect(INNER_X, BRI_BAR_Y, fill, BRI_BAR_H, C_GREEN);
    cmd_frame(INNER_X, BRI_BAR_Y, INNER_W, BRI_BAR_H, 3, C_WHITE);

    /* 当前值文字：先清掉原位置再写，避免长数字残留。
     * 底色必须用页面底色 C_BG，用 C_BTN_BG 会在屏幕上留下深灰色块。 */
    int sc = 4;
    int lh = 8 * sc;
    cmd_rect(INNER_X, BRI_VALUE_Y, INNER_W, lh + 8, C_BG);
    char buf[64];
    snprintf(buf, sizeof(buf), "Current  %d / %d", g_bright, BL_MAX);
    cmd_text(INNER_X, BRI_VALUE_Y, sc, buf, C_WHITE);

    batch_flush();
}

/* 抬手时的命中：轨道或预设按钮 */
static int bright_hit(int x, int y) {
    if (!g_page_bright) return 0;

    if (on_bright_bar(x, y)) {
        set_bright(bright_x_to_value(x));
        draw_bright();
        return 1;
    }

    if (y >= BRI_BTN_Y && y < BRI_BTN_Y + BRI_BTN_H) {
        int vals[3] = { BL_DIM, BL_MID, BL_MAX };
        for (int k = 0; k < 3; k++) {
            int bx = INNER_X + k * (BRI_BTN_W + BRI_BTN_GAP);
            if (x >= bx && x < bx + BRI_BTN_W) {
                set_bright(vals[k]);
                draw_bright();
                return 1;
            }
        }
    }
    return 0;
}

/* 拖动中：按下点落在轨道上就开始跟踪，之后每次移动都更新亮度。
 * 只重绘轨道，不整页重绘。 */
static void bright_drag_start(int x) {
    if (!g_page_bright) return;
    g_dragging = 1;
    g_bright = bright_x_to_value(x);
    char b[64];
    snprintf(b, sizeof(b), "bright %d", g_bright);
    send_cmd(b);
    redraw_bar_only();
}

/* 拖动重绘限频：33ms ≈ 30fps。
 * 触摸事件速率可达 120Hz，全跟会导致大量无意义重绘；
 * 30fps 视觉上足够顺，也不浪费 CPU。 */
#define DRAG_MIN_INTERVAL_MS 33
static long long g_last_drag_ms;

static void bright_drag_move(int x) {
    if (!g_dragging) return;
    int v = bright_x_to_value(x);
    if (v == g_bright) return;        /* 没变化就不做任何事 */

    /* 关键：限频必须连"发给合成器"一起限。
     *
     * 之前的写法是「限频只跳过重绘，brightness 仍然立刻下发」，
     * 结果触摸事件以 120Hz 到达时，每秒发 120 次 socket —— 
     * 比不限频还糟，而且每次连接在服务端都要走一遍 accept/read/close。
     *
     * 现在：整个动作（下发 + 重绘）一起限到 30fps。
     * 松手时 bright_drag_end() 会补发最后一次值，不会出现"最后一段没到"。 */
    long long now = now_ms();
    if (now - g_last_drag_ms < DRAG_MIN_INTERVAL_MS) return;

    g_bright = v;
    g_last_drag_ms = now;

    char b[64];
    snprintf(b, sizeof(b), "bright %d", g_bright);
    send_cmd(b);
    redraw_bar_only();
}

static void bright_drag_end(void) {
    if (!g_dragging) return;
    g_dragging = 0;

    /* 补发最后一次亮度值。
     * 拖动过程中被限频丢掉的那些中间值不用管，
     * 但抬手那一刻的最终值必须送达，否则会感觉"松手位置不准"。 */
    char b[64];
    snprintf(b, sizeof(b), "bright %d", g_bright);
    send_cmd(b);
}

/* ---- 电池页 ----
 * 数据源：/sys/class/power_supply/battery/ 与 .../usb/ 下的属性文件。
 * 具体字段名用 probe_power 在设备上确认过；缺失的项显示 "--"，不报错。 */
static int read_num(const char *path, long *out) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long v = 0;
    int ok = (fscanf(f, "%ld", &v) == 1);
    fclose(f);
    if (ok && out) *out = v;
    return ok ? 0 : -1;
}

static void read_str(const char *path, char *buf, size_t n) {
    buf[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (!fgets(buf, (int)n, f)) buf[0] = 0;
    fclose(f);
    buf[strcspn(buf, "\n\r")] = 0;
}

static void do_battery(void) {
    static char buf[12][128];
    const char *lines[12];
    int n = 0;
    char tmp[128];

    /* 数据源选择说明（2026-11-30 ~ 12-06 实机与内核源码验证）：
     *
     * OPLUS 4.14 充电驱动（drivers/power/oplus/oplus_charger.c）中多处节点
     * 与标准 power_supply 约定不同：
     *     usb/current_max     = 500000   硬编码常量（不可信）
     *     usb/voltage_max     = 5000000  硬编码常量（不可信）
     *     battery/current_max = 2000     硬编码常量（实际 PD 5V/3A 可达 ~2.9A）
     *     battery/charge_now  = charger_volt，实际是充电口 VBUS 电压（单位 mV）
     *     battery/voltage_now = 电池电压（单位 mV）
     *     battery/current_now = 电池电流（单位 mA，负值为充入，正值为放电）
     *
     * 因此这里不读硬编码假值，改读：
     *     typec/port0/power_operation_mode  PD 是否协商
     *     battery/voltage_now               电池电压 (mV)
     *     battery/charge_now                VBUS 输入电压 (mV)
     *     battery/current_now               实际电池电流 (mA)
     */
    long cap = -1, vnow = -1, inow = 0, vbus = -1, temp = -1;
    int has_inow = 0;
    char status[32], health[32], pdmode[32], pdrev[16];

    read_num("/sys/class/power_supply/battery/capacity",    &cap);
    read_num("/sys/class/power_supply/battery/voltage_now", &vnow);
    has_inow = (read_num("/sys/class/power_supply/battery/current_now", &inow) == 0);
    read_num("/sys/class/power_supply/battery/charge_now",  &vbus);
    read_num("/sys/class/power_supply/battery/temp",        &temp);
    read_str("/sys/class/power_supply/battery/status", status, sizeof(status));
    read_str("/sys/class/power_supply/battery/health", health, sizeof(health));
    read_str("/sys/class/typec/port0/power_operation_mode", pdmode, sizeof(pdmode));
    read_str("/sys/class/typec/port0/usb_power_delivery_revision", pdrev, sizeof(pdrev));

    /* 电量 */
    if (cap >= 0) snprintf(tmp, sizeof(tmp), "Capacity : %ld%%", cap);
    else          snprintf(tmp, sizeof(tmp), "Capacity : --");
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 状态 */
    if (status[0]) snprintf(tmp, sizeof(tmp), "Status   : %s", status);
    else           snprintf(tmp, sizeof(tmp), "Status   : --");
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 充电协议：这是判断 PD 是否生效的唯一可靠来源 */
    if (!strcmp(pdmode, "usb_power_delivery")) {
        if (pdrev[0] && pdrev[0] != '0')
            snprintf(tmp, sizeof(tmp),
                     strchr(pdrev, '.') ? "Protocol : USB PD %s" : "Protocol : USB PD %s.0",
                     pdrev);
        else
            snprintf(tmp, sizeof(tmp), "Protocol : USB PD");
    } else if (pdmode[0])
        snprintf(tmp, sizeof(tmp), "Protocol : %s", pdmode);
    else
        snprintf(tmp, sizeof(tmp), "Protocol : --");
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 电池电压：battery/voltage_now 单位 mV */
    if (vnow > 0) snprintf(tmp, sizeof(tmp), "VBAT     : %ld.%02ld V", vnow/1000, (vnow%1000)/10);
    else          snprintf(tmp, sizeof(tmp), "VBAT     : --");
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 充电口电压：OPLUS 驱动把 charger_volt (mV) 暴露在 battery/charge_now */
    if (vbus > 0) snprintf(tmp, sizeof(tmp), "VBUS     : %ld.%02ld V", vbus/1000, (vbus%1000)/10);
    else          snprintf(tmp, sizeof(tmp), "VBUS     : --");
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 电流：单位 mA；内核侧负值为充入电池、正值为电池放电，
     * 展示为 +N mA（充入）/ -N mA（净放电），便于一眼识别 500mA 口是否入不敷出。 */
    long ia = inow < 0 ? -inow : inow;
    if (has_inow) {
        if (inow == 0) snprintf(tmp, sizeof(tmp), "Current  : 0 mA");
        else           snprintf(tmp, sizeof(tmp), "Current  : %c%ld mA", inow < 0 ? '+' : '-', ia);
    } else {
        snprintf(tmp, sizeof(tmp), "Current  : --");
    }
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 电池侧功率：mA * mV = μW，再 /1000 得 mW。
     * 用 long long 避免大电流时溢出。 */
    if (vnow > 0 && has_inow) {
        long mw = (long)(((long long)ia * vnow) / 1000);
        if (inow == 0)
            snprintf(tmp, sizeof(tmp), "Power    : 0.00 W");
        else
            snprintf(tmp, sizeof(tmp), "Power    : %c%ld.%02ld W",
                     inow < 0 ? '+' : '-', mw / 1000, (mw % 1000) / 10);
    } else {
        snprintf(tmp, sizeof(tmp), "Power    : --");
    }
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 温度：单位 0.1℃ */
    if (temp > 0) snprintf(tmp, sizeof(tmp), "Temp     : %ld.%ld C", temp / 10, temp % 10);
    else          snprintf(tmp, sizeof(tmp), "Temp     : --");
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    /* 健康 */
    if (health[0]) snprintf(tmp, sizeof(tmp), "Health   : %s", health);
    else           snprintf(tmp, sizeof(tmp), "Health   : --");
    snprintf(buf[n], sizeof(buf[n]), "%s", tmp); lines[n] = buf[n]; n++;

    show_message("BATTERY", lines, n);
}

/* ---- 日志页 ----
 * 显示 miniinit.log（init.c 写在 SD 上）与 kms-display.log 的尾部。
 * 只读末尾 4KB，避免把整份日志读进内存（SD 卡读取慢）。 */
#define LOG_TAIL    4096
#define LOG_LINES   12

static int read_tail(const char *path, char *out, size_t cap) {
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return -1; }
    long start = sz > (long)cap ? sz - (long)cap : 0;
    if (fseek(f, start, SEEK_SET) != 0) { fclose(f); return -1; }
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = 0;
    return 0;
}

static void do_log(void) {
    static char raw[LOG_TAIL];
    static char buf[LOG_LINES][96];
    const char *lines[LOG_LINES];
    int n = 0;

    if (read_tail("/mnt/sd/miniinit.log", raw, sizeof(raw)) != 0 &&
        read_tail("/tmp/kms-display.log", raw, sizeof(raw)) != 0) {
        show_message("LOG", NULL, 0);
        return;
    }

    /* 从尾部往前数 LOG_LINES 行 */
    int len = (int)strlen(raw);
    int ends[LOG_LINES + 1];
    int cnt = 0;
    for (int i = len - 1; i >= 0 && cnt < LOG_LINES; i--) {
        if (raw[i] == '\n') {
            if (i + 1 < len && raw[i+1]) ends[cnt++] = i + 1;
        }
    }
    if (cnt == 0 && len > 0) ends[cnt++] = 0;

    for (int k = cnt - 1; k >= 0 && n < LOG_LINES; k--) {
        int st = ends[k];
        int en = (k == 0) ? len : ends[k-1];
        if (en <= st) continue;
        int L = en - st;
        if (L > 90) { st = en - 90; L = 90; }
        memcpy(buf[n], raw + st, (size_t)L);
        buf[n][L] = 0;
        buf[n][strcspn(buf[n], "\r\n")] = 0;
        if (buf[n][0]) lines[n] = buf[n], n++;
    }

    if (n == 0) { show_message("LOG", NULL, 0); return; }

    clear_content();
    content_header("SYSTEM LOG (tail)", C_BTN_HI);
    for (int i = 0; i < n; i++)
        cmd_text(INNER_X, CONTENT_Y + 120 + i * 62, 3, buf[i], C_GRAY);
}

/* ---- Wi-Fi 页 ----
 * 复用 /sbin/wifi-up（CONSYS WMT + gen4m）与 iw/ip：
 *   - 顶部状态区：State / SSID(+频段信号) / IPv4 / MAC
 *   - 中部三键：WIFI ON|OFF / SCAN / RECONN（重连 /etc/wpa_supplicant.conf）
 *   - 下部扫描列表：按信号强弱去重展示前 6 个热点，点击开放/已保存热点直连
 */
struct wifi_ap {
    char ssid[64];
    int  freq;
    int  signal;
    int  secured;   /* 1 = WPA/RSN/Privacy, 0 = OPEN */
};

struct wifi_state {
    int  present;       /* 1 = /sys/class/net/wlan0 存在 */
    int  connected;     /* 1 = iw link 显示 Connected */
    int  freq;
    int  signal;
    char ssid[64];
    char ipv4[48];
    char mac[32];
    char saved_ssid[64];
};

static struct wifi_ap g_wifi_aps[WIFI_MAX_SHOW];
static int  g_wifi_nap = 0;
static int  g_wifi_scanned = 0;
static char g_wifi_msg[96] = "Tap ON/OFF, SCAN or RECONN";

static void sanitize_text(char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == 0x7f) *s = ' ';
    }
}

static void wifi_read_saved_ssid(char *out, size_t cap) {
    out[0] = 0;
    const char *paths[2] = { "/etc/wpa_supplicant.conf", "/tmp/wpa.conf" };
    for (int p = 0; p < 2; p++) {
        FILE *f = fopen(paths[p], "r");
        if (!f) continue;
        char l[256];
        while (fgets(l, sizeof(l), f)) {
            char *q = strstr(l, "ssid=\"");
            if (!q) continue;
            q += 6;
            char *e = strchr(q, '"');
            if (!e) continue;
            size_t len = (size_t)(e - q);
            if (len >= cap) len = cap - 1;
            memcpy(out, q, len);
            out[len] = 0;
            sanitize_text(out);
            fclose(f);
            return;
        }
        fclose(f);
    }
}

/* MTK gen4m 开启了 CFG_SUPPORT_PERSIST_NETDEV=1：写 '0' 到 /dev/wmtWifi 关机后，
 * /sys/class/net/wlan0 会保留不注销；而 /proc/net/wlan/country 随 wlanProbe/wlanRemove
 * 严格成对创建与移除，是判断 Wi-Fi 射频真实开关状态的可靠依据。 */
static int wifi_is_on(void) {
    return access("/proc/net/wlan/country", F_OK) == 0 &&
           access("/sys/class/net/wlan0", F_OK) == 0;
}

static void wifi_query_status(struct wifi_state *st) {
    memset(st, 0, sizeof(*st));
    st->signal = -120;
    wifi_read_saved_ssid(st->saved_ssid, sizeof(st->saved_ssid));

    if (!wifi_is_on())
        return;
    st->present = 1;

    read_str("/sys/class/net/wlan0/address", st->mac, sizeof(st->mac));

    FILE *f = popen("ip -4 -o addr show dev wlan0 2>/dev/null", "r");
    if (f) {
        char l[256];
        while (fgets(l, sizeof(l), f)) {
            char *p = strstr(l, "inet ");
            if (p && sscanf(p + 5, "%47s", st->ipv4) == 1)
                break;
        }
        pclose(f);
    }

    f = popen("iw dev wlan0 link 2>/dev/null", "r");
    if (f) {
        char l[256];
        while (fgets(l, sizeof(l), f)) {
            l[strcspn(l, "\r\n")] = 0;
            if (!strncmp(l, "Connected to ", 13)) {
                st->connected = 1;
            } else {
                char *p = l;
                while (*p == ' ' || *p == '\t') p++;
                if (!strncmp(p, "SSID: ", 6)) {
                    snprintf(st->ssid, sizeof(st->ssid), "%s", p + 6);
                    sanitize_text(st->ssid);
                } else if (!strncmp(p, "freq: ", 6)) {
                    st->freq = atoi(p + 6);
                } else if (!strncmp(p, "signal: ", 8)) {
                    st->signal = atoi(p + 8);
                }
            }
        }
        pclose(f);
    }
}

static int run_cmd_argv(const char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int logfd = open("/tmp/wifi-panel.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (logfd >= 0) {
            dup2(logfd, STDOUT_FILENO);
            dup2(logfd, STDERR_FILENO);
            close(logfd);
        }
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int wifi_parse_scan_cmd(const char *cmd, struct wifi_ap *cands, int max_cands) {
    FILE *f = popen(cmd, "r");
    if (!f) return 0;

    int nc = 0;
    struct wifi_ap cur;
    int in_bss = 0;
    memset(&cur, 0, sizeof(cur));
    cur.signal = -120;

    char l[384];
    while (fgets(l, sizeof(l), f)) {
        l[strcspn(l, "\r\n")] = 0;
        if (!strncmp(l, "BSS ", 4)) {
            if (in_bss && cur.ssid[0] && strncmp(cur.ssid, "\\x00", 4) != 0) {
                /* 按 SSID 去重：保留更强信号（相同时优先 5GHz） */
                int found = -1;
                for (int i = 0; i < nc; i++) {
                    if (!strcmp(cands[i].ssid, cur.ssid)) { found = i; break; }
                }
                if (found >= 0) {
                    if (cur.signal > cands[found].signal ||
                        (cur.signal == cands[found].signal && cur.freq > cands[found].freq))
                        cands[found] = cur;
                } else if (nc < max_cands) {
                    cands[nc++] = cur;
                }
            }
            memset(&cur, 0, sizeof(cur));
            cur.signal = -120;
            in_bss = 1;
            continue;
        }
        if (!in_bss) continue;
        char *p = l;
        while (*p == ' ' || *p == '\t') p++;
        if (!strncmp(p, "freq: ", 6)) {
            cur.freq = atoi(p + 6);
        } else if (!strncmp(p, "signal: ", 8)) {
            cur.signal = atoi(p + 8);
        } else if (!strncmp(p, "SSID: ", 6)) {
            snprintf(cur.ssid, sizeof(cur.ssid), "%s", p + 6);
            sanitize_text(cur.ssid);
        } else if (!strncmp(p, "RSN:", 4) || !strncmp(p, "WPA:", 4)) {
            cur.secured = 1;
        } else if (!strncmp(p, "capability:", 11) && strstr(p, "Privacy")) {
            cur.secured = 1;
        }
    }
    pclose(f);

    if (in_bss && cur.ssid[0] && strncmp(cur.ssid, "\\x00", 4) != 0) {
        int found = -1;
        for (int i = 0; i < nc; i++) {
            if (!strcmp(cands[i].ssid, cur.ssid)) { found = i; break; }
        }
        if (found >= 0) {
            if (cur.signal > cands[found].signal ||
                (cur.signal == cands[found].signal && cur.freq > cands[found].freq))
                cands[found] = cur;
        } else if (nc < max_cands) {
            cands[nc++] = cur;
        }
    }
    return nc;
}

static int wifi_do_scan(void) {
    struct wifi_ap cands[64];
    (void)system("ip link set wlan0 up 2>/dev/null");
    int nc = wifi_parse_scan_cmd("iw dev wlan0 scan 2>/dev/null", cands, 64);
    if (nc == 0) {
        /* 刚开启 Wi-Fi 或 wpa_supplicant 正在扫描时 iw 可能返回 -EBUSY，短暂等待后重试一次 */
        usleep(600000);
        nc = wifi_parse_scan_cmd("iw dev wlan0 scan 2>/dev/null", cands, 64);
    }
    if (nc == 0)
        nc = wifi_parse_scan_cmd("iw dev wlan0 scan dump 2>/dev/null", cands, 64);

    /* 按信号从强到弱排序 */
    for (int i = 0; i < nc; i++) {
        for (int j = i + 1; j < nc; j++) {
            if (cands[j].signal > cands[i].signal) {
                struct wifi_ap tmp = cands[i];
                cands[i] = cands[j];
                cands[j] = tmp;
            }
        }
    }

    g_wifi_nap = nc < WIFI_MAX_SHOW ? nc : WIFI_MAX_SHOW;
    for (int i = 0; i < g_wifi_nap; i++)
        g_wifi_aps[i] = cands[i];
    g_wifi_scanned = 1;
    return nc;
}

/* 在执行耗时操作（wifi-up / scan / reconnect）前立即更新底部状态条，给用户即时反馈 */
static void wifi_draw_banner(const char *msg, unsigned int color) {
    batch_begin();
    cmd_rect(INNER_X, WIFI_MSG_Y - 4, INNER_W, 38, C_BG);
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%.42s", msg);
    cmd_text(INNER_X, WIFI_MSG_Y, 3, tmp, color);
    batch_flush();
}

static void draw_wifi(void) {
    struct wifi_state st;
    wifi_query_status(&st);

    batch_begin();

    clear_content();
    content_header("WIFI", C_BTN_HI);

    char line[128];
    int sy = CONTENT_Y + 112;
    int step = 46;

    /* 1. State */
    const char *st_str = "OFF";
    unsigned int st_col = C_GRAY;
    if (st.connected) {
        st_str = "CONNECTED";
        st_col = C_GREEN;
    } else if (st.present) {
        st_str = "UP (not connected)";
        st_col = C_YELLOW;
    }
    snprintf(line, sizeof(line), "State : %s", st_str);
    cmd_text(INNER_X, sy, 3, line, st_col);

    /* 2. SSID + Band + Signal */
    if (st.connected && st.ssid[0]) {
        const char *band = st.freq >= 5000 ? "5G" : (st.freq > 0 ? "2.4G" : "?");
        if (st.signal > -120)
            snprintf(line, sizeof(line), "SSID  : %.20s (%s %ddBm)", st.ssid, band, st.signal);
        else
            snprintf(line, sizeof(line), "SSID  : %.28s", st.ssid);
    } else if (st.saved_ssid[0]) {
        snprintf(line, sizeof(line), "Saved : %.28s", st.saved_ssid);
    } else {
        snprintf(line, sizeof(line), "SSID  : --");
    }
    cmd_text(INNER_X, sy + step, 3, line, C_WHITE);

    /* 3. IPv4 */
    if (st.ipv4[0]) snprintf(line, sizeof(line), "IPv4  : %s", st.ipv4);
    else            snprintf(line, sizeof(line), "IPv4  : --");
    cmd_text(INNER_X, sy + step * 2, 3, line, st.ipv4[0] ? C_GREEN : C_GRAY);

    /* 4. MAC */
    if (st.mac[0]) snprintf(line, sizeof(line), "MAC   : %s", st.mac);
    else           snprintf(line, sizeof(line), "MAC   : --");
    cmd_text(INNER_X, sy + step * 3, 3, line, C_GRAY);

    /* 三个操作按钮：WIFI ON/OFF、SCAN、RECONN */
    const char *blabels[3] = {
        st.present ? "WIFI OFF" : "WIFI ON",
        "SCAN",
        "RECONN"
    };
    unsigned int bacc[3] = {
        st.present ? C_RED : C_GREEN,
        C_BLUE,
        C_YELLOW
    };
    for (int k = 0; k < 3; k++) {
        int bx = INNER_X + k * (WIFI_BTN_W + WIFI_BTN_GAP);
        cmd_rect(bx, WIFI_BTN_Y, WIFI_BTN_W, WIFI_BTN_H, C_BTN_BG);
        cmd_frame(bx, WIFI_BTN_Y, WIFI_BTN_W, WIFI_BTN_H, 3, C_BTN_BD);
        cmd_rect(bx, WIFI_BTN_Y, 8, WIFI_BTN_H, bacc[k]);
        int tw = text_w(4, blabels[k]);
        int tx = bx + (WIFI_BTN_W - tw) / 2;
        if (tx < bx + 14) tx = bx + 14;
        cmd_text(tx, WIFI_BTN_Y + (WIFI_BTN_H - 32) / 2, 4, blabels[k], C_WHITE);
    }

    /* 扫描列表标题 */
    if (!st.present) {
        cmd_text(INNER_X, WIFI_LIST_HDR, 3, "NEARBY NETWORKS (Wi-Fi is OFF)", C_GRAY);
        cmd_text(INNER_X, WIFI_LIST_Y + 20, 3, "Tap WIFI ON to start CONSYS/gen4m", C_GRAY);
    } else if (!g_wifi_scanned) {
        cmd_text(INNER_X, WIFI_LIST_HDR, 3, "NEARBY NETWORKS", C_GRAY);
        cmd_text(INNER_X, WIFI_LIST_Y + 20, 3, "Tap SCAN to search nearby APs", C_GRAY);
    } else if (g_wifi_nap == 0) {
        cmd_text(INNER_X, WIFI_LIST_HDR, 3, "NEARBY NETWORKS (0 found)", C_GRAY);
        cmd_text(INNER_X, WIFI_LIST_Y + 20, 3, "Tap SCAN to retry", C_GRAY);
    } else {
        snprintf(line, sizeof(line), "NEARBY NETWORKS (%d shown, tap row)", g_wifi_nap);
        cmd_text(INNER_X, WIFI_LIST_HDR, 3, line, C_GRAY);

        for (int i = 0; i < g_wifi_nap; i++) {
            struct wifi_ap *ap = &g_wifi_aps[i];
            int ry = WIFI_LIST_Y + i * (WIFI_ROW_H + WIFI_ROW_GAP);
            int is_cur = (st.connected && !strcmp(st.ssid, ap->ssid));
            int is_sav = (st.saved_ssid[0] && !strcmp(st.saved_ssid, ap->ssid));
            unsigned int bd = is_cur ? C_GREEN : (is_sav ? C_BLUE : C_BTN_BD);

            cmd_rect(INNER_X, ry, INNER_W, WIFI_ROW_H, C_BTN_BG);
            cmd_frame(INNER_X, ry, INNER_W, WIFI_ROW_H, 2, bd);

            char left[40];
            if (is_cur) snprintf(left, sizeof(left), "* %.20s", ap->ssid);
            else        snprintf(left, sizeof(left), "%.22s", ap->ssid);
            cmd_text(INNER_X + 20, ry + 20, 3, left, is_cur ? C_GREEN : C_WHITE);

            const char *band = ap->freq >= 5000 ? "5G" : "2G";
            const char *sec  = ap->secured ? (is_sav ? "SAVED" : "WPA") : "OPEN";
            unsigned int scol = ap->signal >= -60 ? C_GREEN :
                               (ap->signal >= -75 ? C_YELLOW : C_GRAY);
            char right[32];
            snprintf(right, sizeof(right), "%s %ddBm %s", band, ap->signal, sec);
            int rw = text_w(3, right);
            int rx = INNER_R - 20 - rw;
            if (rx < INNER_X + 480) rx = INNER_X + 480;
            cmd_text(rx, ry + 20, 3, right, scol);
        }
    }

    /* 底部提示行 */
    snprintf(line, sizeof(line), "%.42s", g_wifi_msg);
    cmd_text(INNER_X, WIFI_MSG_Y, 3, line, C_YELLOW);

    batch_flush();
}

static void drain_touch(int fd) {
    if (fd < 0) return;
    struct input_event ev;
    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
        ;
}

static int wifi_hit(int x, int y, int touch_fd) {
    if (!g_page_wifi) return 0;

    /* 1. 三个动作按钮 */
    if (y >= WIFI_BTN_Y && y < WIFI_BTN_Y + WIFI_BTN_H) {
        for (int k = 0; k < 3; k++) {
            int bx = INNER_X + k * (WIFI_BTN_W + WIFI_BTN_GAP);
            if (x < bx || x >= bx + WIFI_BTN_W) continue;

            if (k == 0) {
                if (wifi_is_on()) {
                    wifi_draw_banner("Powering off Wi-Fi...", C_YELLOW);
                    const char *argv[] = { "/sbin/wifi-up", "off", NULL };
                    int rc = run_cmd_argv(argv);
                    g_wifi_nap = 0;
                    g_wifi_scanned = 0;
                    snprintf(g_wifi_msg, sizeof(g_wifi_msg), "%s",
                             rc == 0 ? "Wi-Fi powered OFF" : "Power off failed");
                } else {
                    wifi_draw_banner("Powering on Wi-Fi (CONSYS)...", C_YELLOW);
                    const char *argv[] = { "/sbin/wifi-up", "up", NULL };
                    int rc = run_cmd_argv(argv);
                    if (rc == 0) {
                        wifi_draw_banner("Wi-Fi ON, scanning nearby APs...", C_YELLOW);
                        int total = wifi_do_scan();
                        if (total > 0)
                            snprintf(g_wifi_msg, sizeof(g_wifi_msg),
                                     "Wi-Fi ON: found %d APs (top %d)", total, g_wifi_nap);
                        else
                            snprintf(g_wifi_msg, sizeof(g_wifi_msg),
                                     "Wi-Fi ON (tap SCAN to retry)");
                    } else {
                        snprintf(g_wifi_msg, sizeof(g_wifi_msg),
                                 "Wi-Fi ON failed (see /tmp/wifi-panel.log)");
                    }
                }
                drain_touch(touch_fd);
                draw_wifi();
                return 1;
            }

            if (k == 1) {
                if (!wifi_is_on()) {
                    snprintf(g_wifi_msg, sizeof(g_wifi_msg), "Wi-Fi is OFF; tap WIFI ON first");
                    draw_wifi();
                    return 1;
                }
                wifi_draw_banner("Scanning nearby APs...", C_YELLOW);
                int total = wifi_do_scan();
                if (total > 0)
                    snprintf(g_wifi_msg, sizeof(g_wifi_msg), "Found %d APs (showing top %d)", total, g_wifi_nap);
                else
                    snprintf(g_wifi_msg, sizeof(g_wifi_msg), "No APs found (check iw / retry)");
                drain_touch(touch_fd);
                draw_wifi();
                return 1;
            }

            if (k == 2) {
                wifi_draw_banner("Reconnecting saved Wi-Fi...", C_YELLOW);
                const char *argv[] = { "/sbin/wifi-up", "reconnect", NULL };
                int rc = run_cmd_argv(argv);
                snprintf(g_wifi_msg, sizeof(g_wifi_msg), "%s",
                         rc == 0 ? "Connected via saved config" : "Reconnect failed (no saved config?)");
                drain_touch(touch_fd);
                draw_wifi();
                return 1;
            }
        }
    }

    /* 2. 点击扫描列表行 */
    if (g_wifi_scanned && g_wifi_nap > 0 && x >= INNER_X && x < INNER_R) {
        for (int i = 0; i < g_wifi_nap; i++) {
            int ry = WIFI_LIST_Y + i * (WIFI_ROW_H + WIFI_ROW_GAP);
            if (y < ry || y >= ry + WIFI_ROW_H) continue;

            struct wifi_ap *ap = &g_wifi_aps[i];
            char saved[64];
            wifi_read_saved_ssid(saved, sizeof(saved));

            if (!ap->secured) {
                wifi_draw_banner("Connecting to open AP...", C_YELLOW);
                const char *argv[] = { "/sbin/wifi-up", "connect", ap->ssid, NULL };
                int rc = run_cmd_argv(argv);
                snprintf(g_wifi_msg, sizeof(g_wifi_msg), "%s: %.24s",
                         rc == 0 ? "Connected" : "Connect failed", ap->ssid);
                drain_touch(touch_fd);
            } else if (saved[0] && !strcmp(saved, ap->ssid)) {
                wifi_draw_banner("Connecting saved AP...", C_YELLOW);
                const char *argv[] = { "/sbin/wifi-up", "reconnect", NULL };
                int rc = run_cmd_argv(argv);
                snprintf(g_wifi_msg, sizeof(g_wifi_msg), "%s: %.24s",
                         rc == 0 ? "Connected" : "Connect failed", ap->ssid);
                drain_touch(touch_fd);
            } else {
                snprintf(g_wifi_msg, sizeof(g_wifi_msg), "WPA: wifi-up connect \"%.16s\" <PSK>", ap->ssid);
            }
            draw_wifi();
            return 1;
        }
    }

    return 0;
}

/* ---- XFCE4 桌面启动页（支持选竖屏 / 横屏） ---- */
static int has_kms_fb_sock(void) {
    struct stat st;
    return stat("/tmp/kms-fb.sock", &st) == 0 && S_ISSOCK(st.st_mode);
}

static void draw_desktop(void) {
    int has_sock   = has_kms_fb_sock();
    int has_script = (access("/sbin/start-xfce", X_OK) == 0);
    int has_bridge = (access("/opt/kms/x11-kms-bridge", X_OK) == 0);
    int ready      = has_sock && has_script && has_bridge;

    batch_begin();
    clear_content();
    content_header("XFCE4 DESKTOP", C_GREEN);

    /* 状态摘要 */
    cmd_text(INNER_X, CONTENT_Y + 125, 3,
             has_sock ? "Display : KMS SHM READY (/tmp/kms-fb.sock)"
                      : "Display : KMS SHM NOT READY (reboot needed)",
             has_sock ? C_GREEN : C_RED);
    cmd_text(INNER_X, CONTENT_Y + 185, 3,
             (has_script && has_bridge)
                 ? "Bridge  : x11-kms-bridge + start-xfce OK"
                 : "Bridge  : not installed on this rootfs",
             (has_script && has_bridge) ? C_GREEN : C_YELLOW);
    cmd_text(INNER_X, CONTENT_Y + 245, 3,
             g_desk_landscape
                 ? "Selected: LANDSCAPE (2400x1080, 2x HiDPI)"
                 : "Selected: PORTRAIT (1080x2400, 2x HiDPI)",
             C_BLUE);

    /* 横竖屏选择按钮（2 选 1） */
    const char *opt_lbl[2] = { "PORTRAIT",  "LANDSCAPE" };
    const char *opt_sub[2] = { "1080x2400", "2400x1080" };
    for (int k = 0; k < 2; k++) {
        int sel = (g_desk_landscape == k);
        int bx  = INNER_X + k * (DESK_OPT_W + DESK_OPT_GAP);
        unsigned int bg = sel ? C_BTN_HI : C_BTN_BG;
        unsigned int bd = sel ? C_WHITE  : C_BTN_BD;
        cmd_rect(bx, DESK_OPT_Y, DESK_OPT_W, DESK_OPT_H, bg);
        cmd_frame(bx, DESK_OPT_Y, DESK_OPT_W, DESK_OPT_H, 4, bd);
        if (sel) cmd_rect(bx, DESK_OPT_Y, 10, DESK_OPT_H, C_GREEN);

        int tw = text_w(4, opt_lbl[k]);
        int tx = bx + (DESK_OPT_W - tw) / 2;
        if (tx < bx + 16) tx = bx + 16;
        cmd_text(tx, DESK_OPT_Y + 34, 4, opt_lbl[k], C_WHITE);

        int sw = text_w(3, opt_sub[k]);
        int sx = bx + (DESK_OPT_W - sw) / 2;
        if (sx < bx + 16) sx = bx + 16;
        cmd_text(sx, DESK_OPT_Y + 92, 3, opt_sub[k], sel ? C_WHITE : C_GRAY);
    }

    /* 主启动按钮 */
    const char *go_lbl = g_desk_landscape
                             ? "LAUNCH XFCE (LANDSCAPE)"
                             : "LAUNCH XFCE (PORTRAIT)";
    unsigned int go_bg = ready ? 0x163826 : C_BTN_BG;
    unsigned int go_bd = ready ? C_GREEN  : C_BTN_BD;
    cmd_rect(INNER_X, DESK_GO_Y, INNER_W, DESK_GO_H, go_bg);
    cmd_frame(INNER_X, DESK_GO_Y, INNER_W, DESK_GO_H, 4, go_bd);
    cmd_rect(INNER_X, DESK_GO_Y, 12, DESK_GO_H, ready ? C_GREEN : C_GRAY);
    int gw = text_w(5, go_lbl);
    int gx = INNER_X + (INNER_W - gw) / 2;
    if (gx < INNER_X + 24) gx = INNER_X + 24;
    cmd_text(gx, DESK_GO_Y + (DESK_GO_H - 40) / 2, 5, go_lbl, ready ? C_WHITE : C_GRAY);

    /* 操作提示与动态状态 */
    cmd_text(INNER_X, CONTENT_Y + 740, 3, "Touch: 1-finger click/drag, 2-finger scroll/rclick", C_GRAY);
    cmd_text(INNER_X, CONTENT_Y + 800, 3, "Exit : tap Back to Panel or run stop-xfce", C_GRAY);
    cmd_text(INNER_X, DESK_MSG_Y, 3, g_desk_msg, ready ? C_YELLOW : C_RED);

    batch_flush();
}

static int desktop_hit(int x, int y, int touch_fd) {
    if (!g_page_desktop) return 0;

    /* 1. 横竖屏切换按钮 */
    if (y >= DESK_OPT_Y && y < DESK_OPT_Y + DESK_OPT_H) {
        for (int k = 0; k < 2; k++) {
            int bx = INNER_X + k * (DESK_OPT_W + DESK_OPT_GAP);
            if (x >= bx && x < bx + DESK_OPT_W) {
                g_desk_landscape = k;
                snprintf(g_desk_msg, sizeof(g_desk_msg),
                         "Selected %s - tap LAUNCH to start",
                         k ? "LANDSCAPE (2400x1080)" : "PORTRAIT (1080x2400)");
                draw_desktop();
                return 1;
            }
        }
    }

    /* 2. LAUNCH XFCE 按钮 */
    if (y >= DESK_GO_Y && y < DESK_GO_Y + DESK_GO_H && x >= INNER_X && x < INNER_R) {
        if (!has_kms_fb_sock()) {
            snprintf(g_desk_msg, sizeof(g_desk_msg), "Need reboot to activate kms-display SHM");
            draw_desktop();
            return 1;
        }
        if (access("/sbin/start-xfce", X_OK) != 0 || access("/opt/kms/x11-kms-bridge", X_OK) != 0) {
            snprintf(g_desk_msg, sizeof(g_desk_msg), "XFCE4 / x11-kms-bridge not installed");
            draw_desktop();
            return 1;
        }

        snprintf(g_desk_msg, sizeof(g_desk_msg), "Starting XFCE4 (%s)...",
                 g_desk_landscape ? "LANDSCAPE" : "PORTRAIT");
        draw_desktop();
        drain_touch(touch_fd);

        pid_t pid = fork();
        if (pid == 0) {
            setsid();
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0) { dup2(dn, 0); if (dn > 2) close(dn); }
            int lg = open("/tmp/panel-xfce.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (lg >= 0) { dup2(lg, 1); dup2(lg, 2); if (lg > 2) close(lg); }
            if (touch_fd > 2) close(touch_fd);
            execl("/sbin/start-xfce", "start-xfce",
                  g_desk_landscape ? "--landscape" : "--portrait", (char *)NULL);
            _exit(127);
        } else if (pid > 0) {
            /* 立即退出 panel，释放触摸设备并避免与 Xvfb/bridge 抢屏幕 */
            g_run = 0;
            return 2;
        } else {
            snprintf(g_desk_msg, sizeof(g_desk_msg), "fork failed: %s", strerror(errno));
            draw_desktop();
            return 1;
        }
    }

    return 0;
}

/* ---- 手势 ----
 * 阈值参考 Android 的经验值：点击容差 24px（约 5mm），
 * 滑动最小位移 120px，长按 600ms。
 */
static int hit_test(int x, int y);        /* 定义在后面 */
static void run_action(int id);          /* 定义在后面 */


#define TAP_SLOP     24
#define SWIPE_MIN    120
#define LONGPRESS_MS 600

static long long now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

/* 位移距离（取 X/Y 中较大的绝对值） */
static int dist_xy(int dx, int dy) {
    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    return ax > ay ? ax : ay;
}

/* 页序：手势左右滑动切换 */
static const int g_page_order[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };   /* 按按钮 id 顺序 */
#define NPAGES ((int)(sizeof(g_page_order)/sizeof(g_page_order[0])))
static int g_page_pos = 0;                                       /* 当前页在 g_page_order 里的下标 */

static void go_page(int pos) {
    if (pos < 0) pos = 0;
    if (pos >= NPAGES) pos = NPAGES - 1;
    if (pos == g_page_pos) return;
    g_page_pos = pos;
    run_action(g_page_order[pos]);
}

/* 水平滑动：右滑上一页，左滑下一页 */
static void swipe_h(int dir) {
    go_page(g_page_pos + (dir > 0 ? -1 : 1));
}

/* 垂直滑动：暂时不换页，先留接口（未来做滚动） */
static void swipe_v(int dir) {
    (void)dir;
}

/* 长按：在按钮上显示该页；空白处长按回到首页 */
static void long_press(int x, int y) {
    int id = hit_test(x, y);
    if (id >= 0) { run_action(id); return; }
    /* 空白处长按：回到第一页 */
    for (int i = 0; i < NPAGES; i++)
        if (g_page_order[i] == 0) { go_page(i); return; }
}

static void run_action(int id) {
    g_page_bright = 0;              /* 先关掉，避免旧页面的条带误命中 */
    g_page_wifi = 0;
    g_page_desktop = 0;
    g_dragging = 0;                 /* 切页时结束任何进行中的拖动 */
    /* 点击按钮时同步页序位置，滑动才会从当前页继发 */
    for (int i = 0; i < NPAGES; i++) {
        if (g_page_order[i] == id) { g_page_pos = i; break; }
    }
    switch (id) {
    case 0: do_system();      break;
    case 1: do_network();     break;
    case 2: do_battery();     break;
    case 3: do_uptime();      break;
    case 4: do_memory();      break;
    case 5: do_touch();       break;
    case 6: do_log();         break;
    case 7: draw_bright();  g_page_bright = 1;  break;
    case 8: draw_wifi();    g_page_wifi = 1;    break;
    case 9: draw_desktop(); g_page_desktop = 1; break;
    }
}

/* ---- 命中测试 ---- */
static int hit_test(int x, int y) {
    for (int i = 0; i < NBTN; i++) {
        struct btn *b = &g_btns[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h)
            return i;
    }
    return -1;
}

/* ---- 触摸设备 ---- */
static int find_touch(char *path, size_t len) {
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *e; int fd_found = -1;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char p[256]; snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        unsigned long abs[8] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) >= 0) {
            int idx = ABS_MT_POSITION_X / (8 * sizeof(long));
            int bit = ABS_MT_POSITION_X % (8 * sizeof(long));
            if (abs[idx] & (1UL << bit)) {
                snprintf(path, len, "%s", p);
                fd_found = fd; break;
            }
        }
        close(fd);
    }
    closedir(d);
    return fd_found;
}

static void sig(int s) { (void)s; g_run = 0; }

int main(void) {
    setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
    signal(SIGTERM, sig);
    signal(SIGINT, sig);

    /* 检查 kms-display */
    if (send_cmd("line 0 0 1 1 000000") < 0) {
        fprintf(stderr, "panel: 无法连接 /tmp/kms.sock\n");
        fprintf(stderr, "请先运行: /tmp/kms-display &\n");
        return 1;
    }

    /* 画界面 */
    cmd_rect(0, 0, SCR_W, SCR_H, C_BG);
    draw_title();
    draw_buttons();
    clear_content();
    content_header("READY", C_BTN_BD);
    cmd_text(80, CONTENT_Y + 150, 4, "Tap a button above", C_GRAY);

    /* 打开触摸 */
    char dev[256] = {0};
    int fd = find_touch(dev, sizeof(dev));
    if (fd < 0) {
        fprintf(stderr, "panel: 找不到触摸设备\n");
        return 1;
    }
    fprintf(stderr, "panel: touch=%s ready\n", dev);

    struct input_event ev;
    int cur_x = 0, cur_y = 0;      /* 当前触点（slot 0） */
    int down = 0, hover = -1;
    int cur_slot = 0;
    /* 一旦收到过 MT 坐标，就不再用 ABS_X/ABS_Y（见下方事件处理的说明） */
    g_got_mt = 0;

    /* 手势状态：
     *   origin_*  按下时的坐标（绝不随滑动更新，否则抬起位置会变成最后一次坐标）
     *   last_*    上一次移动位置，用于判断方向
     *   t_down    按下时间，用于长按判定
     *   moved     累计位移是否已超过阈值 —— 超过后抬起不再触发点击
     */
    int origin_x = 0, origin_y = 0, last_x = 0, last_y = 0;
    int moved = 0;
    long long t_down = 0;

    while (g_run) {
        ssize_t n = read(fd, &ev, sizeof(ev));
        if (n != sizeof(ev)) { usleep(8000); continue; }

        if (ev.type == EV_ABS) {
            switch (ev.code) {
            case ABS_MT_SLOT:
                cur_slot = ev.value;
                break;
            case ABS_MT_TRACKING_ID:
                if (ev.value == -1) {
                    if (cur_slot == 0 && down) {
                        /* 手指抬起：区分点击 / 滑动 / 长按 */
                        long long held = now_ms() - t_down;
                        int dx = last_x - origin_x, dy = last_y - origin_y;

                        if (g_dragging) {
                            /* 拖动结束：亮度已经实时更新过，这里不再重复处理 */
                            bright_drag_end();
                        } else if (!moved && held < LONGPRESS_MS) {
                            /* 点击：用按下点做命中，而不是抬起点 */
                            int id = hit_test(origin_x, origin_y);
                            fprintf(stderr, "panel: tap %d,%d -> btn %d\n",
                                    origin_x, origin_y, id);
                            if (id >= 0) {
                                g_hover = id;
                                draw_buttons();
                                run_action(id);
                                /* 原来这里是 usleep(150000)。
                                 * 批量发送之后，一次页面重绘只发 2 个连接
                                 * （按钮 + 内容），渲染本身几毫秒就完，
                                 * 150ms 的固定等待直接变成了可感知的延迟。
                                 * 缩短到 30ms，只是给按钮高亮一点点可见时间。 */
                                usleep(30000);
                            } else {
                                if (!bright_hit(origin_x, origin_y)) {
                                    if (!wifi_hit(origin_x, origin_y, fd)) {
                                        if (desktop_hit(origin_x, origin_y, fd) == 2) {
                                            down = 0;
                                            break;
                                        }
                                    }
                                }
                            }
                        } else if (moved) {
                            /* 滑动：水平优先 */
                            int adx = dx < 0 ? -dx : dx;
                            int ady = dy < 0 ? -dy : dy;
                            fprintf(stderr, "panel: swipe dx=%d dy=%d\n", dx, dy);
                            if (adx > ady && adx >= SWIPE_MIN) {
                                swipe_h((dx > 0) ? 1 : -1);
                            } else if (ady >= SWIPE_MIN) {
                                swipe_v((dy > 0) ? 1 : -1);
                            }
                        } else {
                            fprintf(stderr, "panel: long press at %d,%d\n",
                                    origin_x, origin_y);
                            long_press(origin_x, origin_y);
                        }

                        g_hover = -1;
                        draw_buttons();
                        down = 0;
                    }
                } else {
                    if (cur_slot == 0) {
                        down = 1; moved = 0;
                        origin_x = origin_y = 0;
                        last_x = last_y = -1;   /* 等 SYN_REPORT 收齐坐标再定 */
                        t_down = now_ms();
                    }
                }
                break;
            case ABS_MT_POSITION_X:
                /* 只更新坐标；起点与位移在 SYN_REPORT 里统一处理，
                 * 否则 X/Y 事件到达顺序不同会让起点用到上一帧的陈旧值。 */
                if (cur_slot == 0) { cur_x = ev.value; g_got_mt = 1; }
                break;
            case ABS_MT_POSITION_Y:
                if (cur_slot == 0) { cur_y = ev.value; g_got_mt = 1; }
                break;
            /* 不要在 MT 设备上让 ABS_X/ABS_Y 覆盖 MT 坐标。
             *
             * 有些触摸驱动在单指模式下会同时发 ABS_X/ABS_Y 和 ABS_MT_POSITION_X/Y。
             * 两套坐标系若不完全一致（比如 ABS_X 是缩放过的），
             * 后到达的那个就会污染当前触点，表现为"点击位置漂移"。
             *
             * 这里只在没收到过任何 MT 坐标时才用 ABS_X/ABS_Y 兜底。 */
            case ABS_X:
                if (!g_got_mt) cur_x = ev.value;
                break;
            case ABS_Y:
                if (!g_got_mt) cur_y = ev.value;
                break;
            }
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            if (ev.value == 1) {
                down = 1; moved = 0;
                origin_x = origin_y = 0;
                last_x = -1;            /* 等 SYN_REPORT 收齐坐标再定起点 */
                t_down = now_ms();
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            /* 一帧事件收齐：此时 cur_x/cur_y 是完整一致的触点坐标 */
            if (down) {
                if (last_x < 0) {                 /* 首帧：确定起点 */
                    origin_x = cur_x; origin_y = cur_y;
                    /* 起点落在亮度轨上：进入拖动模式，之后跟随手指 */
                    if (g_page_bright && on_bright_bar(cur_x, cur_y))
                        bright_drag_start(cur_x);
                } else if (dist_xy(cur_x - origin_x, cur_y - origin_y) >= TAP_SLOP) {
                    moved = 1;
                }
                last_x = cur_x; last_y = cur_y;
                if (g_dragging) bright_drag_move(cur_x);
            }
            int h = hit_test(cur_x, cur_y);
            if (h != hover) {
                hover = h;
                if (g_hover != hover) {
                    g_hover = hover;
                    draw_buttons();
                }
            }
        }
    }

    close(fd);
    fprintf(stderr, "panel: exit\n");
    return 0;
}
