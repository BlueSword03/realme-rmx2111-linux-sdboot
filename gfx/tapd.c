/*
 * tapd —— 触摸点可视化守护进程
 *
 * 读取 /dev/input/eventN 的触摸事件，在屏幕上实时画出触摸点。
 *
 * 依赖：kms-display 正在运行（提供 /tmp/kms.sock）
 *
 * 用法：
 *   tapd                 # 自动找触摸设备，画白点
 *   tapd --probe         # 只打印坐标，不画
 *   tapd --calib         # 四角校准模式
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
#include <linux/input.h>

#define SOCK_PATH   "/tmp/kms.sock"
#define SCREEN_W    1080
#define SCREEN_H    2400
#define MAX_POINTS  10

struct point { int active; int x, y; };

static struct point g_pts[MAX_POINTS];
static int g_cur = 0;
static volatile int g_run = 1;

/* ---- 发送命令到 kms-display ---- */
static int send_cmd(const char *cmd) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, SOCK_PATH, sizeof(a.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd); return -1;
    }
    ssize_t n = write(fd, cmd, strlen(cmd));
    close(fd);
    return n > 0 ? 0 : -1;
}

/* ---- 自动查找触摸设备 ---- */
static int find_touch(char *path, size_t len) {
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char p[256];
        snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;

        unsigned long abs[8] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) >= 0) {
            int idx = ABS_MT_POSITION_X / (8 * sizeof(long));
            int bit = ABS_MT_POSITION_X % (8 * sizeof(long));
            if (abs[idx] & (1UL << bit)) {
                char name[128] = {0};
                ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
                printf("tapd: 找到触摸设备 %s (%s)\n", p, name);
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

/* ---- 坐标范围 ---- */
static int g_max_x = SCREEN_W - 1, g_max_y = SCREEN_H - 1;
static int g_min_x = 0, g_min_y = 0;

static void read_abs_range(int fd) {
    struct input_absinfo ai;
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0) {
        g_min_x = ai.minimum; g_max_x = ai.maximum;
    }
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0) {
        g_min_y = ai.minimum; g_max_y = ai.maximum;
    }
    printf("tapd: X %d..%d  Y %d..%d\n", g_min_x, g_max_x, g_min_y, g_max_y);
}

/* 触摸坐标 → 屏幕坐标 */
static int map_x(int tx) {
    if (g_max_x <= g_min_x) return tx;
    return (tx - g_min_x) * (SCREEN_W - 1) / (g_max_x - g_min_x);
}
static int map_y(int ty) {
    if (g_max_y <= g_min_y) return ty;
    return (ty - g_min_y) * (SCREEN_H - 1) / (g_max_y - g_min_y);
}

/* ---- 画点：用小矩形拼成圆 ---- */
static void draw_point(int x, int y, int r, unsigned int color) {
    char cmd[256];
    /* 用几条横线拼成接近圆形的十字 */
    for (int dy = -r; dy <= r; dy += 4) {
        int w = r - abs(dy) / 2;
        if (w <= 0) continue;
        snprintf(cmd, sizeof(cmd), "rect %d %d %d 4 %06X",
                 x - w, y + dy, w * 2, color);
        send_cmd(cmd);
    }
}

static void draw_cross(int x, int y, unsigned int color) {
    char cmd[192];
    snprintf(cmd, sizeof(cmd), "rect %d %d 3 60 %06X", x - 1, y - 30, color);
    send_cmd(cmd);
    snprintf(cmd, sizeof(cmd), "rect %d %d 60 3 %06X", x - 30, y - 1, color);
    send_cmd(cmd);
}

static void sig(int s) { (void)s; g_run = 0; }

int main(int argc, char **argv) {
    int probe = 0, calib = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--probe")) probe = 1;
        if (!strcmp(argv[i], "--calib")) calib = 1;
    }

    signal(SIGTERM, sig);
    signal(SIGINT, sig);

    char dev[256] = {0};
    int fd = find_touch(dev, sizeof(dev));
    if (fd < 0) {
        fprintf(stderr, "tapd: 未找到触摸设备\n");
        return 1;
    }
    read_abs_range(fd);

    if (!probe) {
        printf("tapd: 清屏并准备绘制\n");
        send_cmd("clear 101820");
        send_cmd("text 60 100 4 TOUCH TEST");
        send_cmd("text 60 180 3 Tap the screen");
    }

    if (calib) {
        printf("tapd: 校准模式 —— 请依次点击四个角\n");
        const char *names[] = {"左上", "右上", "左下", "右下"};
        int cx[4] = {0}, cy[4] = {0};
        for (int c = 0; c < 4; c++) {
            printf("  请点击【%s角】...\n", names[c]); fflush(stdout);
            int done = 0;
            struct input_event ev;
            while (!done && g_run) {
                if (read(fd, &ev, sizeof(ev)) != sizeof(ev)) { usleep(5000); continue; }
                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_MT_POSITION_X) cx[c] = ev.value;
                    if (ev.code == ABS_MT_POSITION_Y) cy[c] = ev.value;
                }
                if (ev.type == EV_KEY && ev.code == BTN_TOUCH && ev.value == 0) done = 1;
                if (ev.type == EV_ABS && ev.code == ABS_MT_TRACKING_ID && ev.value == -1) done = 1;
            }
            printf("    raw=(%d,%d)  screen=(%d,%d)\n",
                   cx[c], cy[c], map_x(cx[c]), map_y(cy[c]));
            usleep(200000);
        }
        printf("\n=== 校准结果 ===\n");
        printf("  左上 raw(%d,%d) → screen(%d,%d)\n", cx[0],cy[0], map_x(cx[0]),map_y(cy[0]));
        printf("  右上 raw(%d,%d) → screen(%d,%d)\n", cx[1],cy[1], map_x(cx[1]),map_y(cy[1]));
        printf("  左下 raw(%d,%d) → screen(%d,%d)\n", cx[2],cy[2], map_x(cx[2]),map_y(cy[2]));
        printf("  右下 raw(%d,%d) → screen(%d,%d)\n", cx[3],cy[3], map_x(cx[3]),map_y(cy[3]));
        printf("\n  方向判断:\n");
        printf("    X: 左上%s右上\n", cx[0] < cx[1] ? " < " : " > ");
        printf("    Y: 左上%s左下\n", cy[0] < cy[2] ? " < " : " > ");
        close(fd);
        return 0;
    }

    /* 实时绘制 */
    printf("tapd: 开始监听触摸（Ctrl-C 退出）\n");
    struct input_event ev;
    int dmap_x = 0, dmap_y = 0;   /* 当前手指位置 */

    while (g_run) {
        ssize_t n = read(fd, &ev, sizeof(ev));
        if (n != sizeof(ev)) { usleep(5000); continue; }

        if (ev.type == EV_ABS) {
            switch (ev.code) {
            case ABS_MT_SLOT: g_cur = ev.value; break;
            case ABS_MT_TRACKING_ID:
                if (ev.value == -1) {
                    g_pts[g_cur].active = 0;
                } else {
                    g_pts[g_cur].active = 1;
                }
                break;
            case ABS_MT_POSITION_X:
                g_pts[g_cur].x = map_x(ev.value); break;
            case ABS_MT_POSITION_Y:
                g_pts[g_cur].y = map_y(ev.value); break;
            case ABS_X: dmap_x = map_x(ev.value); break;
            case ABS_Y: dmap_y = map_y(ev.value); break;
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            /* 一帧结束，重绘 */
            int any = 0;
            for (int i = 0; i < MAX_POINTS; i++) {
                if (!g_pts[i].active) continue;
                any = 1;
                if (probe) {
                    printf("  slot%d screen=(%d,%d)\n", i, g_pts[i].x, g_pts[i].y);
                } else {
                    draw_point(g_pts[i].x, g_pts[i].y, 25, 0x00FF00);
                    draw_cross(g_pts[i].x, g_pts[i].y, 0xFFFFFF);
                }
            }
            if (!probe && !any && dmap_x) {
                /* 单点协议：用 BTN_TOUCH 判断 */
            }
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            if (ev.value == 0) {
                for (int i = 0; i < MAX_POINTS; i++) g_pts[i].active = 0;
            } else {
                g_pts[0].active = 1;
                g_pts[0].x = dmap_x;
                g_pts[0].y = dmap_y;
            }
        }
    }

    close(fd);
    printf("tapd: 退出\n");
    return 0;
}
