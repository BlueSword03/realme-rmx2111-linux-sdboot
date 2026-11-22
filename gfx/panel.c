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
    const char *sub;      /* 可选第二行标签 */
};

static struct btn g_btns[] = {
    { "SYSTEM",  60,  260, 460, 260, C_BLUE,   0, NULL },
    { "NETWORK", 560, 260, 460, 260, C_GREEN,  1, NULL },
    { "UPTIME",  60,  560, 460, 260, C_YELLOW, 2, NULL },
    { "MEMORY",  560, 560, 460, 260, C_YELLOW, 3, NULL },
    { "TOUCH",   60,  860, 460, 260, C_BLUE,   4, NULL },
    { "DISPLAY", 560, 860, 460, 260, C_GREEN,  5, "BRIGHT" },
};
#define NBTN ((int)(sizeof(g_btns)/sizeof(g_btns[0])))

/* 亮度条几何：主循环用同一组常量做命中测试。
 * 内容区边框在 x=40..1040、y=1220..2000（厚 3px），所有元素必须留出内边距，
 * 之前预设按钮末端到 x=1080 直接画到了屏外，命中测试也随之失效。 */
#define BAR_X       80
#define BAR_Y       1420
#define BAR_W       920      /* 80 .. 1000，留 40 内边距 */
#define BAR_H       110
#define PRESET_Y    (BAR_Y + 160)   /* 1580 */
#define PRESET_H    120
#define PRESET_W    280
#define PRESET_GAP  40
#define PRESET_X0   80              /* 80 / 400 / 720，末端 1000 */

static int g_bright_page;   /* 1 = 当前显示的是亮度面板 */
static void set_bright_page(int v) { g_bright_page = v; }

#define CONTENT_Y   1220
#define CONTENT_H   780      /* 到 2000 为止，下方 2060 留给状态栏 */

static int g_hover = -1;
static int g_run = 1;

/* ---- socket: one long-lived connection, one write per frame ----
 *
 * v1 opened a fresh connection per command, so a single redraw of the button
 * grid cost ~30 connect/accept/close cycles. kms-display now consumes whole
 * batches, so we buffer every command of a frame and flush it once.
 */
#define TXBUF 32768

static int  g_sock = -1;
static char g_tx[TXBUF];
static size_t g_txn = 0;

static int sock_connect(void) {
    if (g_sock >= 0) return 0;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, SOCK, sizeof(a.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { close(fd); return -1; }
    g_sock = fd;
    return 0;
}

static void sock_drop(void) {
    if (g_sock >= 0) { close(g_sock); g_sock = -1; }
    g_txn = 0;
}

static int tx_flush(void) {
    if (g_txn == 0) return 0;
    if (sock_connect() < 0) { g_txn = 0; return -1; }
    size_t sent = 0;
    while (sent < g_txn) {
        ssize_t n = write(g_sock, g_tx + sent, g_txn - sent);
        if (n <= 0) { sock_drop(); return -1; }
        sent += (size_t)n;
    }
    g_txn = 0;
    return 0;
}

static void tx(const char *line) {
    size_t L = strlen(line);
    if (g_txn + L + 1 > TXBUF) tx_flush();
    if (L + 1 > TXBUF) return;                 /* 单条超限，丢弃 */
    memcpy(g_tx + g_txn, line, L);
    g_txn += L;
    g_tx[g_txn++] = '\n';
}

/* 立即发送一条命令（用于探测连接可用性） */
static int send_cmd(const char *cmd) {
    tx(cmd);
    return tx_flush();
}

static void cmd_rect(int x,int y,int w,int h,unsigned int c){
    char b[128]; snprintf(b,sizeof(b),"rect %d %d %d %d %06X",x,y,w,h,c); tx(b);
}
static void cmd_frame(int x,int y,int w,int h,int t,unsigned int c){
    char b[128]; snprintf(b,sizeof(b),"frame %d %d %d %d %d %06X",x,y,w,h,t,c); tx(b);
}
static void cmd_text(int x,int y,int s,const char *txt,unsigned int c){
    char b[320];
    snprintf(b,sizeof(b),"text %d %d %d %06X %s",x,y,s,c & 0xFFFFFF,txt);
    tx(b);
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
    /* 标签：8x8 字模 × 4 = 32px 高/行；有第二行时两行垂直居中 */
    int sc = b->sub ? 4 : 5;
    int lh = 8 * sc;
    int rows = b->sub ? 2 : 1;
    int top = b->y + (b->h - rows * lh - (rows - 1) * 10) / 2;

    const char *txt[2] = { b->label, b->sub };
    for (int r = 0; r < rows; r++) {
        if (!txt[r]) continue;
        int tw = (int)strlen(txt[r]) * lh;
        int tx = b->x + (b->w - tw) / 2;
        if (tx < b->x + 20) tx = b->x + 20;
        cmd_text(tx, top + r * (lh + 10), sc, txt[r],
                 r == 0 ? C_WHITE : C_GRAY);
    }
}

static void draw_buttons(void) {
    for (int i = 0; i < NBTN; i++)
        draw_button(&g_btns[i], i == g_hover);
    tx_flush();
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
    clear_content();
    content_header(title, C_BTN_HI);
    for (int i = 0; i < n; i++) {
        /* 4 倍缩放：每字符 32px，(1080-160)/32 = 28 字符 */
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%.27s", lines[i]);
        cmd_text(80, CONTENT_Y + 140 + i * 70, 4, tmp, C_WHITE);
    }
    tx_flush();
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

/* ---- 亮度面板 ---- */
/* 三档预设，覆盖夜间 / 日间 / 强光下三种场景 */
#define BR_DIM    120
#define BR_MID    700
#define BR_MAX    2047

static int g_bright = BR_MAX;

static void set_bright(int v) {
    if (v > BR_MAX) v = BR_MAX;
    if (v < 1) v = 1;
    g_bright = v;
    char b[64];
    snprintf(b, sizeof(b), "bright %d", v);
    send_cmd(b);
}

static void draw_bright(void) {
    static char buf[8][64];
    const char *lines[8];
    int n = 0;

    clear_content();
    content_header("BRIGHTNESS", C_GREEN);

    snprintf(buf[n], sizeof(buf[n]), "Current  %d / %d", g_bright, BR_MAX);
    lines[n] = buf[n]; n++;
    snprintf(buf[n], sizeof(buf[n]), "Tap the bar to set");
    lines[n] = buf[n]; n++;

    for (int i = 0; i < n; i++) {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%.27s", lines[i]);
        cmd_text(80, CONTENT_Y + 140 + i * 70, 4, tmp, C_WHITE);
    }

    /* 亮度条：几何位置固定，主循环用它做命中测试 */
    cmd_rect(BAR_X, BAR_Y, BAR_W, BAR_H, C_BTN_BD);
    int fill = (int)((long long)BAR_W * g_bright / BR_MAX);
    cmd_rect(BAR_X, BAR_Y, fill, BAR_H, C_GREEN);

    /* 预设按钮：三格等宽，四字居中 */
    static const char *pl[3] = { "DIM", "MID", "MAX" };
    for (int k = 0; k < 3; k++) {
        int px = PRESET_X0 + k * (PRESET_W + PRESET_GAP);
        cmd_frame(px, PRESET_Y, PRESET_W, PRESET_H, 3, C_BTN_BD);
        int lh = 8 * 4;
        int tw = (int)strlen(pl[k]) * lh;
        cmd_text(px + (PRESET_W - tw) / 2, PRESET_Y + (PRESET_H - lh) / 2,
                 4, pl[k], C_WHITE);
    }
}

static void do_bright(void) { draw_bright(); tx_flush(); }

static void run_action(int id) {
    switch (id) {
    case 0: set_bright_page(0); do_system();  break;
    case 1: set_bright_page(0); do_network(); break;
    case 2: set_bright_page(0); do_uptime();  break;
    case 3: set_bright_page(0); do_memory();  break;
    case 4: set_bright_page(0); do_touch();   break;
    case 5: do_bright(); break;   /* 亮度页，主循环另做条带命中 */
    }
    set_bright_page(id == 5);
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

/* 亮度面板刚打开时，点击亮度条 / 预设按钮要能直接生效 */
static void set_bright_page(int v);

static void bright_hit(int x, int y) {
    if (!g_bright_page) return;
    /* 预设按钮 */
    if (y >= PRESET_Y && y < PRESET_Y + PRESET_H) {
        int v[3] = { BR_DIM, BR_MID, BR_MAX };
        for (int k = 0; k < 3; k++) {
            int px = PRESET_X0 + k * (PRESET_W + PRESET_GAP);
            if (x >= px && x < px + PRESET_W) { set_bright(v[k]); do_bright(); return; }
        }
    }
    /* 亮度条本体 */
    if (x >= BAR_X && x < BAR_X + BAR_W && y >= BAR_Y && y < BAR_Y + BAR_H) {
        int v = (int)((long long)(x - BAR_X) * BR_MAX / BAR_W);
        set_bright(v);
        do_bright();
    }
}

static void sig(int s) { (void)s; g_run = 0; }

int main(void) {
    signal(SIGTERM, sig);
    signal(SIGINT, sig);

    /* 检查 kms-display */
    if (send_cmd("line 0 0 1 1 000000") < 0) {
        fprintf(stderr, "panel: 无法连接 /tmp/kms.sock\n");
        fprintf(stderr, "请先运行: /tmp/kms-display &\n");
        return 1;
    }

    /* 画界面 */
    /* 只清自己负责的版面（标题 + 按钮 + 内容区，到 2040 为止）。
     * 之前整屏清到 2400，会在 statusd 先画完之后把状态栏擦掉 —— 这正是
     * 开机后状态栏消失、要等下一次 3 秒刷新才出现的原因。 */
    cmd_rect(0, 0, SCR_W, CONTENT_Y + CONTENT_H + 40, C_BG);
    draw_title();
    draw_buttons();
    clear_content();
    content_header("READY", C_BTN_BD);
    cmd_text(80, CONTENT_Y + 150, 4, "Tap a button above", C_GRAY);
    tx_flush();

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
    int press_x = 0, press_y = 0;  /* 按下的位置，抬起时用这个 */
    int down = 0, hover = -1;
    int cur_slot = 0;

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
                    /* 该 slot 抬起 */
                    if (cur_slot == 0 && down) {
                        int id = hit_test(press_x, press_y);
                        fprintf(stderr, "panel: release slot0 at (%d,%d) -> btn %d\n",
                                press_x, press_y, id);
                        if (id >= 0) {
                            g_hover = id;
                            draw_buttons();
                            run_action(id);
                            usleep(150000);
                        } else {
                            /* 不在按钮上：可能是亮度条 */
                            bright_hit(press_x, press_y);
                        }
                        g_hover = -1;
                        draw_buttons();
                        down = 0;
                    }
                } else {
                    if (cur_slot == 0) { down = 1; press_x = cur_x; press_y = cur_y; }
                }
                break;
            case ABS_MT_POSITION_X:
                if (cur_slot == 0) {
                    cur_x = ev.value;
                    if (down) { press_x = cur_x; }   /* 滑动时更新 */
                }
                break;
            case ABS_MT_POSITION_Y:
                if (cur_slot == 0) {
                    cur_y = ev.value;
                    if (down) { press_y = cur_y; }
                }
                break;
            case ABS_X: cur_x = ev.value; break;
            case ABS_Y: cur_y = ev.value; break;
            }
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            if (ev.value == 1) {
                down = 1;
                press_x = cur_x;
                press_y = cur_y;
                fprintf(stderr, "panel: down at (%d,%d)\n", cur_x, cur_y);
            } else if (ev.value == 0) {
                if (down) {
                    int id = hit_test(press_x, press_y);
                    fprintf(stderr, "panel: up at (%d,%d) -> btn %d\n",
                            press_x, press_y, id);
                    if (id >= 0) {
                        g_hover = id;
                        draw_buttons();
                        run_action(id);
                        usleep(150000);
                    } else {
                        bright_hit(press_x, press_y);
                    }
                    g_hover = -1;
                    draw_buttons();
                }
                down = 0;
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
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
