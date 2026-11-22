/*
 * RMX2111 启动选择菜单 —— 在 recovery 里运行
 *
 * 用音量键选择、电源键确认，把对应的 boot 镜像写入 boot 分区。
 *
 * 设备实测（2026-11-20）：
 *   /dev/input/event1  Name="mtk-kpd"
 *   KEY 114 = 音量下, 115 = 音量上, 116 = 电源
 *
 * 镜像约定（放在 SD 卡根目录）：
 *   boot_android.img   ← 原厂 Android 内核
 *   boot_sdboot.img    ← SD-Boot Linux
 *
 * 编译：
 *   clang --target=aarch64-linux-musl --sysroot=... -static -O2 \
 *         -rtlib=compiler-rt --unwindlib=none -o menu menu.c <rt>
 */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/mount.h>
#include <sys/stat.h>

#define KPD_DEV      "/dev/input/event1"
#define BOOT_PART    "/dev/block/by-name/boot"
#define SD_MNT       "/tmp/sd_boot"   /* 真实 SD 卡挂载点 */
#define IMG_ANDROID  SD_MNT "/boot_android.img"
#define IMG_LINUX    SD_MNT "/boot_sdboot.img"

#define KEY_VOLUP    115
#define KEY_VOLDOWN  114
#define KEY_POWER    116

static int g_kpd = -1;

/* ---------- 屏幕输出 ---------- */
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* ---------- 初始化为 raw 模式，避免 tty 行缓冲 ---------- */
static void kpd_open(void) {
    g_kpd = open(KPD_DEV, O_RDONLY | O_NONBLOCK);
}

/* 清空待处理事件 */
static void kpd_drain(void) {
    struct input_event ev;
    if (g_kpd < 0) return;
    while (read(g_kpd, &ev, sizeof(ev)) == sizeof(ev)) { /* discard */ }
}

/* 等待一个按键按下（返回 keycode），超时返回 -1 */
static int kpd_wait(int timeout_ms) {
    struct input_event ev;
    int elapsed = 0;
    if (g_kpd < 0) return -1;

    while (elapsed < timeout_ms) {
        while (read(g_kpd, &ev, sizeof(ev)) == sizeof(ev)) {
            if (ev.type == EV_KEY && ev.value == 1) {   /* 1 = 按下 */
                if (ev.code == KEY_VOLUP || ev.code == KEY_VOLDOWN ||
                    ev.code == KEY_POWER) {
                    /* 等松开，避免连发 */
                    struct input_event e2;
                    int guard = 0;
                    while (guard++ < 200) {
                        if (read(g_kpd, &e2, sizeof(e2)) == sizeof(e2) &&
                            e2.type == EV_KEY && e2.code == ev.code &&
                            e2.value == 0) break;
                        usleep(10000);
                    }
                    kpd_drain();
                    return ev.code;
                }
            }
        }
        usleep(20000);
        elapsed += 20;
    }
    return -1;
}

/* ---------- 检查镜像是否存在 ---------- */
static int exists(const char *p) { return access(p, R_OK) == 0; }

/* ---------- 把镜像写入 boot 分区 ---------- */
static int flash_boot(const char *img, const char *label) {
    say("");
    say("正在写入 %s ...", label);

    FILE *src = fopen(img, "rb");
    if (!src) { say("  打开 %s 失败: %s", img, strerror(errno)); return -1; }

    int dst = open(BOOT_PART, O_WRONLY);
    if (dst < 0) { say("  打开 %s 失败: %s", BOOT_PART, strerror(errno)); fclose(src); return -1; }

    char buf[65536];
    size_t total = 0, n;
    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
        ssize_t w = write(dst, buf, n);
        if (w != (ssize_t)n) {
            say("  写入失败: %s", strerror(errno));
            close(dst); fclose(src);
            return -1;
        }
        total += n;
    }
    fsync(dst);
    close(dst);
    fclose(src);

    say("  完成: %zu 字节", total);
    return 0;
}

/* ---------- 菜单 ---------- */
/* 挂载真实 SD 卡（TWRP 下 /sdcard 指向 /data，不是 SD 卡） */
static int ensure_sd_mounted(void) {
    if (access(SD_MNT "/boot_android.img", R_OK) == 0 ||
        access(SD_MNT "/boot_sdboot.img", R_OK) == 0) {
        return 0;   /* 已挂载 */
    }
    mkdir(SD_MNT, 0755);
    if (mount("/dev/block/mmcblk0p1", SD_MNT, "vfat", 0, "") != 0) {
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    char *items[2] = { "启动 Android", "启动 SD Linux" };
    char *imgs[2]  = { IMG_ANDROID, IMG_LINUX };
    int avail[2];
    int sel = 0;

    /* 先确保 SD 卡挂载 */
    ensure_sd_mounted();

    /* 判断哪些镜像存在 */
    avail[0] = exists(IMG_ANDROID);
    avail[1] = exists(IMG_LINUX);

    /* 默认选第一个可用的 */
    for (int i = 0; i < 2; i++) if (avail[i]) { sel = i; break; }

    kpd_open();
    kpd_drain();

    for (;;) {
        /* 渲染菜单 */
        printf("\033[2J\033[H");   /* 清屏 */
        say("==========================================");
        say("        RMX2111 启动选择");
        say("==========================================");
        say("");
        for (int i = 0; i < 2; i++) {
            char mark = (i == sel) ? '>' : ' ';
            char ok   = avail[i] ? ' ' : 'x';
            say("  %c [%c] %s", mark, ok, items[i]);
        }
        say("");
        say("------------------------------------------");
        say("  音量上/下 = 移动    电源键 = 确认");
        if (!avail[0] || !avail[1]) say("  (x = 镜像文件缺失)");
        say("==========================================");

        int key = kpd_wait(60000);   /* 60 秒无操作 */
        if (key < 0) {
            /* 超时：默认选项 */
            say("");
            say("超时，使用默认选项");
            break;
        }

        if (key == KEY_VOLDOWN) {
            sel = (sel + 1) % 2;
        } else if (key == KEY_VOLUP) {
            sel = (sel + 1) % 2;   /* 只有两项，上下效果相同 */
        } else if (key == KEY_POWER) {
            if (!avail[sel]) {
                say("");
                say("该选项不可用（镜像缺失），请选择其它");
                sleep(2);
                continue;
            }
            break;
        }
    }

    say("");
    say("已选择: %s", items[sel]);

    if (flash_boot(imgs[sel], items[sel]) != 0) {
        say("写入失败，保持原状");
        say("按任意键退出...");
        kpd_wait(30000);
        return 1;
    }

    say("");
    say("写入成功，即将重启...");
    sleep(2);
    sync();
    reboot(RB_AUTOBOOT);
    return 0;
}
