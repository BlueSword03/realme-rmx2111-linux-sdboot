/*
 * probe_wifi -- WiFi 能力探针（静态 aarch64-musl）
 *
 * 目的：在不写任何 UI 的前提下，确认这台设备上 WiFi 到底卡在哪一步。
 *   - 内核驱动有没有注册（/sys/class/net 下有没有 wlan*
 *   - 固件是否被成功加载（/proc/wlan* / dmesg）
 *   - MTK combo 节点是否存在（/dev/stpbt / /dev/wmtWifi）
 *
 * 用法: probe_wifi
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>

static void ls(const char *path, const char *hdr) {
    printf("=== %s ===\n", hdr);
    DIR *d = opendir(path);
    if (!d) { printf("  [x] %s 不存在\n\n", path); return; }
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        printf("  %s\n", e->d_name);
        n++;
    }
    closedir(d);
    if (!n) printf("  (空)\n");
    printf("\n");
}

static void exists(const char *p) {
    printf("  %-34s %s\n", p, access(p, F_OK) == 0 ? "存在" : "--");
}

static void cat(const char *p) {
    FILE *f = fopen(p, "r");
    if (!f) { printf("  %-34s <无>\n", p); return; }
    char b[160] = {0};
    if (!fgets(b, sizeof(b), f)) b[0] = 0;
    fclose(f);
    b[strcspn(b, "\n")] = 0;
    printf("  %-34s %s\n", p, b);
}

int main(void) {
    ls("/sys/class/net", "网络接口");
    ls("/sys/class/ieee80211", "ieee80211 (mac80211 注册的 WiFi 设备)");

    printf("=== 设备节点 ===\n");
    exists("/dev/wmtWifi");
    exists("/dev/stpbt");
    exists("/dev/WMTIoctl");
    exists("/dev/wmtdetect");
    exists("/dev/gps4301");
    printf("\n");

    printf("=== MTK 专有节点 ===\n");
    cat("/proc/wlan0/stats");
    cat("/proc/net/wireless");
    cat("/proc/mtk_wifi/status");
    cat("/sys/module/wlan/parameters/wifi_power_on");
    printf("\n");

    printf("=== 固件（内核请求顺序）===\n");
    /* gen4m soc2_2x2 profile 在 flavor 为空时的尝试顺序 */
    exists("/lib/firmware/WIFI_RAM_CODE_soc2_0_3_1.bin");
    exists("/lib/firmware/WIFI_RAM_CODE_soc2_0_3_1");
    exists("/lib/firmware/WIFI_RAM_CODE_soc2_0");
    exists("/lib/firmware/WIFI_RAM_CODE_soc2_0.bin");
    printf("  -- 其它 flavor 变体 --\n");
    exists("/lib/firmware/WIFI_RAM_CODE_soc2_0_3c_1.bin");
    exists("/lib/firmware/WIFI_RAM_CODE_soc2_0_3d_1.bin");
    printf("\n");

    printf("=== 固件大小 ===\n");
    const char *fws[] = {
        "/lib/firmware/WIFI_RAM_CODE_soc2_0_3_1.bin",
        "/lib/firmware/WIFI_RAM_CODE_soc2_0_3c_1.bin",
        "/lib/firmware/WIFI_RAM_CODE_soc2_0_3d_1.bin",
        NULL
    };
    for (int i = 0; fws[i]; i++) {
        FILE *f = fopen(fws[i], "rb");
        if (!f) { printf("  %-46s <无>\n", fws[i]); continue; }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fclose(f);
        printf("  %-46s %ld bytes\n", fws[i], sz);
    }
    printf("\n");

    printf("=== 内核是否编入 WiFi ===\n");
    exists("/sys/module/wlan");
    exists("/sys/module/connadapter");
    cat("/sys/module/wlan/refcnt");

    printf("\n提示：再看内核日志确认驱动状态\n");
    printf("  dmesg | grep -iE 'wlan|conn|wmt|wifi' | tail -20\n");
    printf("  dmesg | grep -iE 'request_firmware|firmware.*fail' | tail -10\n");
    return 0;
}
