/*
 * probe_power -- 电池/充电信息探针（静态 aarch64-musl）
 *
 * 目的：在写 UI 之前确认这台设备上到底有哪些电源信息可用、字段名是什么。
 * 直接列目录，不依赖任何 shell 工具。
 *
 * 用法: probe_power
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>

static void lsdir(const char *path, int maxfiles) {
    DIR *d = opendir(path);
    if (!d) { printf("  [x] %s 打不开\n", path); return; }
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d)) && n < maxfiles) {
        if (e->d_name[0] == '.') continue;
        printf("      %s\n", e->d_name);
        n++;
    }
    closedir(d);
}

static void showval(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { printf("  %-52s <无>\n", path); return; }
    char b[128] = {0};
    size_t n = fread(b, 1, sizeof(b) - 1, f);
    fclose(f);
    while (n > 0 && (b[n-1] == '\n' || b[n-1] == '\r')) b[--n] = 0;
    printf("  %-52s %s\n", path, b);
}

int main(void) {
    printf("=== /sys/class/power_supply ===\n");
    lsdir("/sys/class/power_supply", 20);

    printf("\n=== 各 power_supply 的属性 ===\n");
    const char *names[] = { "battery", "usb", "ac", "charger", "pc_port", NULL };
    const char *props[] = {
        "status", "capacity", "voltage_now", "current_now",
        "charge_counter", "energy_now", "power_now",
        "temp", "health", "present", "online", "type",
        "constant_charge_current", "input_current_limit", "charge_type", NULL
    };
    for (int i = 0; names[i]; i++) {
        char p[256];
        snprintf(p, sizeof(p), "/sys/class/power_supply/%s", names[i]);
        if (access(p, F_OK) != 0) continue;
        printf("\n  [%s]\n", names[i]);
        for (int k = 0; props[k]; k++) {
            char q[320];
            snprintf(q, sizeof(q), "%s/%s", p, props[k]);
            if (access(q, F_OK) == 0) showval(q);
        }
    }

    printf("\n=== MTK 专有接口 ===\n");
    struct { const char *path; } procs[] = {
        { "/proc/battery/dump_log" },
        { "/proc/mtk_battery_cmd/current_cmd" },
        { "/proc/mtk_battery_cmd/en_power_path" },
        { "/proc/mtk_battery_cmd/en_safety_timer" },
        { "/proc/charger/dump_log" },
        { NULL }
    };
    for (int i = 0; procs[i].path; i++)
        showval(procs[i].path);

    printf("\n=== hwmon / thermal（温度） ===\n");
    lsdir("/sys/class/thermal", 20);
    for (int z = 0; z < 6; z++) {
        char t[128], ty[128];
        snprintf(t, sizeof(t), "/sys/class/thermal/thermal_zone%d/temp", z);
        snprintf(ty, sizeof(ty), "/sys/class/thermal/thermal_zone%d/type", z);
        if (access(t, F_OK) != 0) continue;
        FILE *f = fopen(ty, "r");
        char name[64] = "?";
        if (f) { if (!fgets(name, sizeof(name), f)) name[0] = 0; fclose(f); }
        name[strcspn(name, "\n")] = 0;
        printf("  zone%d (%s): ", z, name);
        showval(t);
    }
    return 0;
}
