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
};

static struct btn g_btns[] = {
    { "SYSTEM",  60,  260, 460, 260, C_BLUE,   0 },
    { "NETWORK", 560, 260, 460, 260, C_GREEN,  1 },
    { "UPTIME",  60,  560, 460, 260, C_YELLOW, 2 },
    { "MEMORY",  560, 560, 460, 260, C_YELLOW, 3 },
    { "TOUCH",   60,  860, 460, 260, C_BLUE,   4 },
    { "ABOUT",   560, 860, 460, 260, C_BLUE,   5 },
};
#define NBTN ((int)(sizeof(g_btns)/sizeof(g_btns[0])))

#define CONTENT_Y   1220
#define CONTENT_H   780      /* 到 2000 为止，下方 2060 留给状态栏 */

static int g_hover = -1;
static int g_run = 1;

/* ---- socket ---- */
static int send_cmd(const char *cmd) {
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
static void cmd_text(int x,int y,int s,const char *txt,unsigned int c){
    char b[320];
    snprintf(b,sizeof(b),"text %d %d %d %06X %s",x,y,s,c & 0xFFFFFF,txt);
    send_cmd(b);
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
    int len = (int)strlen(b->label);
    int tw = len * 8 * 5;
    int tx = b->x + (b->w - tw) / 2;
    int ty = b->y + (b->h - 40) / 2;
    if (tx < b->x + 20) tx = b->x + 20;
    cmd_text(tx, ty, 5, b->label, C_WHITE);
}

static void draw_buttons(void) {
    for (int i = 0; i < NBTN; i++)
        draw_button(&g_btns[i], i == g_hover);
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

static void run_action(int id) {
    switch (id) {
    case 0: do_system();  break;
    case 1: do_network(); break;
    case 2: do_uptime();  break;
    case 3: do_memory();  break;
    case 4: do_touch();   break;
    case 5: do_about();   break;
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
