/*
 * statusd —— 系统状态实时刷新守护进程
 *
 * 每 N 秒采集一次系统状态，绘制到屏幕底部状态栏。
 * 与 panel 共享 kms.sock，互不干扰（各画各的区域）。
 *
 * 用法: statusd [间隔秒数，默认 3]
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>

#define SOCK        "/tmp/kms.sock"
#define SCR_W       1080
#define SCR_H       2400

/* 状态栏位置：底部，避开 panel 的内容区 */
#define BAR_Y       2060
#define BAR_H       320

#define C_BG        0x0D1117
#define C_WHITE     0xFFFFFF
#define C_GRAY      0x8B949E
#define C_GREEN     0x3FB950
#define C_RED       0xF85149
#define C_YELLOW    0xD29922
#define C_BLUE      0x58A6FF
#define C_BAR_BG    0x161B22
#define C_BAR_BD    0x30363D

static volatile int g_run = 1;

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

static void rect(int x,int y,int w,int h,unsigned int c){
    char b[128]; snprintf(b,sizeof(b),"rect %d %d %d %d %06X",x,y,w,h,c&0xFFFFFF); send_cmd(b);
}
static void frame(int x,int y,int w,int h,int t,unsigned int c){
    char b[128]; snprintf(b,sizeof(b),"frame %d %d %d %d %d %06X",x,y,w,h,t,c&0xFFFFFF); send_cmd(b);
}
/* TTF 文字：s 表示 8*s 像素高，与原 8x8 点阵布局兼容 */
static void text(int x,int y,int s,const char *t,unsigned int c){
    char b[320]; snprintf(b,sizeof(b),"ttext %d %d %d %06X %s",x,y,s*8,c&0xFFFFFF,t); send_cmd(b);
}

/* ---- 采集 ---- */


static double read_cpu_load(void) {
    static long long prev_total = 0, prev_idle = 0;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return -1;
    char line[256];
    if (!fgets(line, sizeof(line), f)) { fclose(f); return -1; }
    fclose(f);

    long long u=0,n=0,s=0,i=0,w=0,ir=0,si=0,st=0;
    sscanf(line, "cpu %lld %lld %lld %lld %lld %lld %lld %lld",
           &u,&n,&s,&i,&w,&ir,&si,&st);
    long long total = u+n+s+i+w+ir+si+st;
    long long idle = i + w;

    double pct = -1;
    if (prev_total > 0 && total > prev_total) {
        long long dt = total - prev_total;
        long long di = idle - prev_idle;
        pct = 100.0 * (double)(dt - di) / (double)dt;
    }
    prev_total = total; prev_idle = idle;
    return pct;
}

struct meminfo { long total_kb, avail_kb, free_kb; };
static void read_mem(struct meminfo *m) {
    m->total_kb = m->avail_kb = m->free_kb = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        long v;
        if (sscanf(line, "MemTotal: %ld", &v) == 1)     m->total_kb = v;
        if (sscanf(line, "MemAvailable: %ld", &v) == 1) m->avail_kb = v;
        if (sscanf(line, "MemFree: %ld", &v) == 1)      m->free_kb = v;
    }
    fclose(f);
}

/* 温度：MTK thermal zone */
static int read_temp(void) {
    const char *paths[] = {
        "/sys/class/thermal/thermal_zone0/temp",
        "/sys/class/thermal/thermal_zone1/temp",
        NULL
    };
    for (int i = 0; paths[i]; i++) {
        FILE *f = fopen(paths[i], "r");
        if (!f) continue;
        long v = 0;
        int ok = (fscanf(f, "%ld", &v) == 1);
        fclose(f);
        if (ok) return (int)(v / 1000);
    }
    return -1;
}

static double read_uptime(void) {
    FILE *f = fopen("/proc/uptime", "r");
    if (!f) return 0;
    double up = 0;
    if (fscanf(f, "%lf", &up) != 1) up = 0;
    fclose(f);
    return up;
}

/* 网络：是否有 IPv4 */
static int net_up(char *ip, size_t len) {
    ip[0] = 0;
    FILE *f = fopen("/proc/net/route", "r");
    if (!f) return 0;
    char line[256];
    int has = 0;
    if (fgets(line, sizeof(line), f)) {   /* 表头 */
        while (fgets(line, sizeof(line), f)) {
            char iface[32]; unsigned dest;
            if (sscanf(line, "%31s %x", iface, &dest) == 2 && dest == 0) { has = 1; break; }
        }
    }
    fclose(f);

    /* 取 rndis0 的 IP */
    FILE *a = popen("ip -4 -o addr show rndis0 2>/dev/null", "r");
    if (a) {
        char l[256];
        if (fgets(l, sizeof(l), a)) {
            char *p = strstr(l, "inet ");
            if (p) sscanf(p + 5, "%63s", ip);
        }
        pclose(a);
    }
    return has;
}

/* ---- 绘制状态栏 ---- */
static void draw_bar(void) {
    /* 背景 */
    rect(0, BAR_Y, SCR_W, BAR_H, C_BAR_BG);
    frame(40, BAR_Y + 10, SCR_W - 80, BAR_H - 20, 3, C_BAR_BD);

    /* CPU */
    double load = read_cpu_load();
    char buf[64];
    if (load < 0) snprintf(buf, sizeof(buf), "CPU  --%%");
    else          snprintf(buf, sizeof(buf), "CPU  %3.0f%%", load);
    text(70, BAR_Y + 40, 3, buf, load > 80 ? C_RED : (load > 50 ? C_YELLOW : C_GREEN));

    /* 内存 */
    struct meminfo m;
    read_mem(&m);
    if (m.total_kb > 0) {
        int used_pct = (int)(100.0 * (double)(m.total_kb - m.avail_kb) / (double)m.total_kb);
        snprintf(buf, sizeof(buf), "MEM  %d%%  %ldM/%ldM",
                 used_pct, (m.total_kb - m.avail_kb) / 1024, m.total_kb / 1024);
    } else {
        snprintf(buf, sizeof(buf), "MEM  --");
    }
    text(400, BAR_Y + 40, 3, buf, C_BLUE);

    /* 温度 */
    int t = read_temp();
    if (t >= 0) snprintf(buf, sizeof(buf), "TEMP %dC", t);
    else        snprintf(buf, sizeof(buf), "TEMP --");
    text(70, BAR_Y + 100, 3, buf, t > 60 ? C_RED : (t > 45 ? C_YELLOW : C_GREEN));

    /* 运行时间 */
    double up = read_uptime();
    int h = (int)(up / 3600), mi = ((int)up % 3600) / 60;
    snprintf(buf, sizeof(buf), "UP   %dh%02dm", h, mi);
    text(400, BAR_Y + 100, 3, buf, C_GRAY);

    /* 网络（单独一行，不和时钟抢位置） */
    char ip[64];
    int up_ok = net_up(ip, sizeof(ip));
    if (up_ok && ip[0]) snprintf(buf, sizeof(buf), "NET  %s", ip);
    else if (up_ok)     snprintf(buf, sizeof(buf), "NET  no-ip");
    else                snprintf(buf, sizeof(buf), "NET  down");
    text(70, BAR_Y + 160, 3, buf, (up_ok && ip[0]) ? C_GREEN : C_RED);

    /* 时间（右对齐，避免和 NET 重叠：从 x=760 开始） */
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d",
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    text(780, BAR_Y + 160, 3, buf, C_WHITE);

    /* 进程数（单独一行）
     * 直接数 /proc/<pid> 目录，不走 shell 管道：busybox 的 grep 把 '^\['
     * 当成非法正则字符类，原来的写法每轮都会刷 "bad regex" 错误，
     * 而且拿到的数字是空的。内核线程（comm 以 '[' 开头）单独排除。 */
    int nproc = 0;
    FILE *ps = popen("ps 2>/dev/null | grep -v '^[' | grep -vc '[k' ", "r");
    if (ps) { if (fscanf(ps, "%d", &nproc) != 1) nproc = 0; pclose(ps); }
    if (nproc > 0) nproc--;   /* 去掉表头 */
    snprintf(buf, sizeof(buf), "PROC %d", nproc);
    text(70, BAR_Y + 220, 3, buf, C_GRAY);

    /* 行分隔线，视觉上分区 */
    rect(60, BAR_Y + 145, SCR_W - 120, 2, C_BAR_BD);

}

static void sig(int s) { (void)s; g_run = 0; }

int main(int argc, char **argv) {
    int interval = 3;
    if (argc > 1) {
        interval = atoi(argv[1]);
        if (interval < 1) interval = 1;
        if (interval > 60) interval = 60;
    }

    signal(SIGTERM, sig);
    signal(SIGINT, sig);
    signal(SIGPIPE, SIG_IGN);

    /* 等 kms-display 就绪 */
    int ready = 0;
    for (int i = 0; i < 30; i++) {
        if (send_cmd("line 0 0 1 1 000000") == 0) { ready = 1; break; }
        usleep(200000);
    }
    if (!ready) {
        fprintf(stderr, "statusd: kms.sock not available\n");
        return 1;
    }

    fprintf(stderr, "statusd: interval=%ds\n", interval);

    /* 第一次采集（建立 CPU 基线） */
    read_cpu_load();
    sleep(1);

    while (g_run) {
        /* 声明重绘区间，让合成器先把状态栏从扫描帧同步到绘制帧，
         * 否则双缓冲下局部重绘会残留上一帧的内容。 */
        char seek[64];
        snprintf(seek, sizeof(seek), "seek 0 %d %d %d",
                 BAR_Y - 4, SCR_W, BAR_H + 8);
        send_cmd(seek);

        draw_bar();
        for (int i = 0; i < interval * 10 && g_run; i++)
            usleep(100000);
    }

    fprintf(stderr, "statusd: exit\n");
    return 0;
}
