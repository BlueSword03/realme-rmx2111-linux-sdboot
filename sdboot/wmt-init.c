/*
 * wmt-init.c - Native Linux userspace bringup daemon for MT6853 CONSYS (WMT + Wi-Fi)
 *
 * Replaces Android's wmt_loader + wmt_launcher with a single static aarch64-musl
 * binary (zero bionic/Android property dependencies):
 *   Phase 1 (/dev/wmtdetect): initialize CONSYS HW, register built-in WMT/BT/GPS/FM/WLAN
 *                             drivers (creates /dev/stpwmt and /dev/wmtWifi), query A-die ID.
 *   Phase 2 (/dev/stpwmt):    configure WMT_SOC.cfg + BTIF STP mode, then serve kernel
 *                             ul_cmd requests ("srh_patch", "srh_rom_patch", etc.).
 *
 * Usage:
 *   wmt-init [-f /lib/firmware] [-a 3c_1|3d_1] [-r /tmp/wmt-init.ready]
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- /dev/wmtdetect ioctls (from common_detect/wmt_detect.h) ---- */
#define WMT_DETECT_IOC_MAGIC             'w'
#define COMBO_IOCTL_GET_CHIP_ID          _IOR(WMT_DETECT_IOC_MAGIC, 0, int)
#define COMBO_IOCTL_SET_CHIP_ID          _IOW(WMT_DETECT_IOC_MAGIC, 1, int)
#define COMBO_IOCTL_GET_SOC_CHIP_ID      _IOR(WMT_DETECT_IOC_MAGIC, 3, int)
#define COMBO_IOCTL_DO_MODULE_INIT       _IOR(WMT_DETECT_IOC_MAGIC, 4, int)
#define COMBO_IOCTL_MODULE_CLEANUP       _IOR(WMT_DETECT_IOC_MAGIC, 5, int)
#define COMBO_IOCTL_GET_ADIE_CHIP_ID     _IOR(WMT_DETECT_IOC_MAGIC, 9, int)
#define COMBO_IOCTL_CONNSYS_SOC_HW_INIT  _IOR(WMT_DETECT_IOC_MAGIC, 10, int)

/* ---- /dev/stpwmt ioctls (from common_main/linux/wmt_dev.c) ---- */
#define WMT_IOC_MAGIC                    0xa0
#define WMT_IOCTL_SET_PATCH_NAME         _IOW(WMT_IOC_MAGIC, 4, char *)
#define WMT_IOCTL_SET_STP_MODE           _IOW(WMT_IOC_MAGIC, 5, int)
#define WMT_IOCTL_FUNC_ONOFF_CTRL        _IOW(WMT_IOC_MAGIC, 6, int)
#define WMT_IOCTL_LPBK_POWER_CTRL        _IOW(WMT_IOC_MAGIC, 7, int)
#define WMT_IOCTL_GET_CHIP_INFO          _IOR(WMT_IOC_MAGIC, 12, int)
#define WMT_IOCTL_SET_LAUNCHER_KILL      _IOW(WMT_IOC_MAGIC, 13, int)
#define WMT_IOCTL_SET_PATCH_NUM          _IOW(WMT_IOC_MAGIC, 14, int)
#define WMT_IOCTL_SET_PATCH_INFO         _IOW(WMT_IOC_MAGIC, 15, char *)
#define WMT_IOCTL_WMT_CFG_NAME           _IOWR(WMT_IOC_MAGIC, 21, char *)
#define WMT_IOCTL_WMT_QUERY_CHIPID       _IOR(WMT_IOC_MAGIC, 22, int)
#define WMT_IOCTL_WMT_TELL_CHIPID        _IOW(WMT_IOC_MAGIC, 23, int)
#define WMT_IOCTL_SET_ROM_PATCH_INFO     _IOW(WMT_IOC_MAGIC, 31, char *)

#define STP_BTIF_FULL                    0x03
#define WMT_FM_COMM                      0x02

struct wmt_patch_info {
    uint32_t dowloadSeq;
    uint8_t  addRess[4];
    uint8_t  patchName[256];
};

struct wmt_rom_patch_info {
    uint32_t type;
    uint8_t  addRess[4];
    uint8_t  patchName[256];
};

/* Compile-time ABI guards against stock MT6853 4.14 kernel headers */
_Static_assert(COMBO_IOCTL_DO_MODULE_INIT == 0x80047704U, "COMBO_IOCTL_DO_MODULE_INIT ABI mismatch");
_Static_assert(COMBO_IOCTL_CONNSYS_SOC_HW_INIT == 0x8004770aU, "CONNSYS_SOC_HW_INIT ABI mismatch");
_Static_assert(WMT_IOCTL_SET_STP_MODE == 0x4004a005U, "WMT_IOCTL_SET_STP_MODE ABI mismatch");
_Static_assert(WMT_IOCTL_SET_PATCH_INFO == 0x4008a00fU, "WMT_IOCTL_SET_PATCH_INFO ABI mismatch");
_Static_assert(WMT_IOCTL_WMT_CFG_NAME == 0xc008a015U, "WMT_IOCTL_WMT_CFG_NAME ABI mismatch");
_Static_assert(WMT_IOCTL_SET_ROM_PATCH_INFO == 0x4008a01fU, "WMT_IOCTL_SET_ROM_PATCH_INFO ABI mismatch");
_Static_assert(sizeof(struct wmt_patch_info) == 264, "wmt_patch_info size mismatch");
_Static_assert(sizeof(struct wmt_rom_patch_info) == 264, "wmt_rom_patch_info size mismatch");

static volatile sig_atomic_t g_stop = 0;
static int g_stpwmt_fd = -1;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void write_sysfs_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return;
    ssize_t n = write(fd, val, strlen(val));
    (void)n;
    close(fd);
}

static int wait_for_dev(const char *path, int timeout_ms)
{
    struct stat st;
    int waited = 0;
    while (waited < timeout_ms) {
        if (stat(path, &st) == 0)
            return 0;
        usleep(50 * 1000);
        waited += 50;
    }
    return -1;
}

static int read_header(const char *dir, const char *name, uint8_t hdr[32])
{
    char full[512];
    int n = snprintf(full, sizeof(full), "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= sizeof(full))
        return -1;
    int fd = open(full, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t r = read(fd, hdr, 32);
    close(fd);
    return (r == 32) ? 0 : -1;
}

static const char *chip_to_prefix(int chip_id)
{
    switch (chip_id) {
    case 0x6779:
    case 0x6853:
    case 0x6873:
        return "soc2_0";
    case 0x6781:
    case 0x6833:
    case 0x6855:
        return "soc2_2";
    default:
        return "soc2_0";
    }
}

static const char *adie_to_pattern(int chip_id, int adie_id)
{
    if (chip_id == 0x6853) {
        if (adie_id == 0x6635)
            return "3d_1";
        if (adie_id == 0x6631)
            return "3c_1";
    }
    if (adie_id == 0x6635)
        return "3d_1";
    return "3c_1";
}

/*
 * Phase 1: equivalent to Android's /vendor/bin/wmt_loader
 */
static int run_wmt_loader(int *out_chip_id, int *out_adie_id)
{
    if (wait_for_dev("/dev/wmtdetect", 5000) < 0) {
        fprintf(stderr, "[wmt-init] ERROR: /dev/wmtdetect not found\n");
        return -1;
    }

    int fd = open("/dev/wmtdetect", O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "[wmt-init] ERROR: open(/dev/wmtdetect): %s\n", strerror(errno));
        return -1;
    }

    int ret = ioctl(fd, COMBO_IOCTL_CONNSYS_SOC_HW_INIT, 0UL);
    printf("[wmt-init] CONNSYS_SOC_HW_INIT -> %d (errno=%d)\n", ret, ret < 0 ? errno : 0);

    int chip_id = ioctl(fd, COMBO_IOCTL_GET_SOC_CHIP_ID, 0UL);
    printf("[wmt-init] GET_SOC_CHIP_ID -> 0x%x\n", chip_id);
    if (chip_id <= 0) {
        chip_id = 0x6853;
        printf("[wmt-init] fallback chip_id -> 0x%x\n", chip_id);
    }

    ret = ioctl(fd, COMBO_IOCTL_SET_CHIP_ID, (unsigned long)chip_id);
    printf("[wmt-init] SET_CHIP_ID(0x%x) -> %d\n", chip_id, ret);

    ret = ioctl(fd, COMBO_IOCTL_MODULE_CLEANUP, (unsigned long)chip_id);
    printf("[wmt-init] MODULE_CLEANUP(0x%x) -> %d\n", chip_id, ret);

    ret = ioctl(fd, COMBO_IOCTL_DO_MODULE_INIT, (unsigned long)chip_id);
    printf("[wmt-init] DO_MODULE_INIT(0x%x) -> %d\n", chip_id, ret);

    int adie_id = ioctl(fd, COMBO_IOCTL_GET_ADIE_CHIP_ID, 0UL);
    printf("[wmt-init] GET_ADIE_CHIP_ID -> 0x%x\n", adie_id);

    close(fd);

    if (out_chip_id)
        *out_chip_id = chip_id;
    if (out_adie_id)
        *out_adie_id = adie_id;
    return 0;
}

static int handle_srh_patch(int fd, const char *fw_dir, const char *pattern)
{
    int chip_id = ioctl(fd, WMT_IOCTL_GET_CHIP_INFO, 0UL);
    int hw_ver  = ioctl(fd, WMT_IOCTL_GET_CHIP_INFO, 1UL);
    int fw_ver  = ioctl(fd, WMT_IOCTL_GET_CHIP_INFO, 2UL);
    printf("[wmt-init] srh_patch: chip=0x%x hw=0x%x fw=0x%x pattern=%s\n",
           chip_id, hw_ver, fw_ver, pattern);

    char prefix[32];
    snprintf(prefix, sizeof(prefix), "%s_patch", chip_to_prefix(chip_id));

    for (int strict = 1; strict >= 0; strict--) {
        DIR *dp = opendir(fw_dir);
        if (!dp) {
            fprintf(stderr, "[wmt-init] opendir(%s): %s\n", fw_dir, strerror(errno));
            return -1;
        }
        int sent = 0;
        int set_num_done = 0;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strncmp(de->d_name, prefix, strlen(prefix)) != 0)
                continue;
            if (pattern && pattern[0] && strstr(de->d_name, pattern) == NULL)
                continue;

            uint8_t hdr[32];
            if (read_header(fw_dir, de->d_name, hdr) < 0)
                continue;

            uint16_t patch_sw_ver = ((uint16_t)hdr[0x16] << 8) | hdr[0x17];
            printf("[wmt-init]   cand %s: sw_ver=0x%04x info=[%02x %02x %02x %02x]\n",
                   de->d_name, patch_sw_ver, hdr[0x18], hdr[0x19], hdr[0x1a], hdr[0x1b]);

            if (strict && fw_ver >= 0 && (hdr[0x17] != (uint8_t)(fw_ver & 0xff)))
                continue;

            uint8_t patch_num = hdr[0x18] >> 4;
            uint8_t seq = hdr[0x18] & 0x0f;
            if (patch_num == 0 || seq == 0)
                continue;

            if (!set_num_done) {
                int rnum = ioctl(fd, WMT_IOCTL_SET_PATCH_NUM, (unsigned long)patch_num);
                printf("[wmt-init]   SET_PATCH_NUM(%u) -> %d\n", patch_num, rnum);
                set_num_done = 1;
            }

            struct wmt_patch_info info;
            memset(&info, 0, sizeof(info));
            info.dowloadSeq = seq;
            info.addRess[0] = 0x00;
            info.addRess[1] = hdr[0x19];
            info.addRess[2] = hdr[0x1a];
            info.addRess[3] = hdr[0x1b];
            snprintf((char *)info.patchName, sizeof(info.patchName), "%s", de->d_name);

            int rinfo = ioctl(fd, WMT_IOCTL_SET_PATCH_INFO, &info);
            printf("[wmt-init]   SET_PATCH_INFO(seq=%u name=%s addr=%02x%02x%02x%02x) -> %d\n",
                   info.dowloadSeq, info.patchName,
                   info.addRess[0], info.addRess[1], info.addRess[2], info.addRess[3], rinfo);
            if (rinfo == 0)
                sent++;
        }
        closedir(dp);
        if (sent > 0)
            return 0;
    }

    fprintf(stderr, "[wmt-init] ERROR: no matching MCU patch found in %s\n", fw_dir);
    return -1;
}

static int handle_srh_rom_patch(int fd, const char *fw_dir, const char *pattern)
{
    int chip_id = ioctl(fd, WMT_IOCTL_GET_CHIP_INFO, 0UL);
    int fw_ver  = ioctl(fd, WMT_IOCTL_GET_CHIP_INFO, 2UL);
    printf("[wmt-init] srh_rom_patch: chip=0x%x fw=0x%x pattern=%s\n",
           chip_id, fw_ver, pattern);

    char prefix[32];
    snprintf(prefix, sizeof(prefix), "%s_ram", chip_to_prefix(chip_id));

    for (int strict = 1; strict >= 0; strict--) {
        DIR *dp = opendir(fw_dir);
        if (!dp) {
            fprintf(stderr, "[wmt-init] opendir(%s): %s\n", fw_dir, strerror(errno));
            return -1;
        }
        int sent = 0;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strncmp(de->d_name, prefix, strlen(prefix)) != 0)
                continue;
            if (pattern && pattern[0] && strstr(de->d_name, pattern) == NULL)
                continue;

            uint8_t hdr[32];
            if (read_header(fw_dir, de->d_name, hdr) < 0)
                continue;

            if (strict && fw_ver >= 0 && (hdr[0x17] != (uint8_t)(fw_ver & 0xff)))
                continue;

            if ((hdr[0x1b] & 0xf0) == 0 || hdr[0x1f] > 5)
                continue;

            struct wmt_rom_patch_info info;
            memset(&info, 0, sizeof(info));
            info.type = hdr[0x1f];
            info.addRess[0] = 0x00;
            info.addRess[1] = hdr[0x19];
            info.addRess[2] = hdr[0x1a];
            info.addRess[3] = hdr[0x1b];
            snprintf((char *)info.patchName, sizeof(info.patchName), "%s", de->d_name);

            int r = ioctl(fd, WMT_IOCTL_SET_ROM_PATCH_INFO, &info);
            printf("[wmt-init]   SET_ROM_PATCH_INFO(type=%u name=%s addr=%02x%02x%02x%02x) -> %d\n",
                   info.type, info.patchName,
                   info.addRess[0], info.addRess[1], info.addRess[2], info.addRess[3], r);
            if (r == 0)
                sent++;
        }
        closedir(dp);
        if (sent > 0)
            return 0;
    }

    fprintf(stderr, "[wmt-init] ERROR: no matching ROM/RAM patch found in %s\n", fw_dir);
    return -1;
}

int main(int argc, char **argv)
{
    const char *fw_dir = "/lib/firmware";
    const char *override_pat = NULL;
    const char *ready_file = "/tmp/wmt-init.ready";

    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            fw_dir = argv[++i];
        } else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
            override_pat = argv[++i];
        } else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            ready_file = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [-f /lib/firmware] [-a 3c_1|3d_1] [-r /tmp/wmt-init.ready]\n", argv[0]);
            return 0;
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    /*
     * Kernel has CONFIG_FW_LOADER_USER_HELPER_FALLBACK=y; shorten udev fallback
     * timeout from 60s to 1s so optional missing files (e.g. wifi_sigma.cfg,
     * wifi.cfg, txpowerctrl.cfg) don't exceed WMT's 18.5s WLAN_PROBE timeout.
     */
    write_sysfs_str("/sys/class/firmware/timeout", "1");

    int chip_id = 0x6853;
    int adie_id = 0;
    if (run_wmt_loader(&chip_id, &adie_id) < 0)
        return 1;

    const char *pattern = override_pat ? override_pat : adie_to_pattern(chip_id, adie_id);
    printf("[wmt-init] selected patch pattern: %s (chip=0x%x adie=0x%x)\n",
           pattern, chip_id, adie_id);

    if (wait_for_dev("/dev/stpwmt", 5000) < 0) {
        fprintf(stderr, "[wmt-init] ERROR: /dev/stpwmt did not appear after DO_MODULE_INIT\n");
        return 1;
    }

    int fd = open("/dev/stpwmt", O_RDWR | O_NOCTTY);
    if (fd < 0) {
        fprintf(stderr, "[wmt-init] ERROR: open(/dev/stpwmt): %s\n", strerror(errno));
        return 1;
    }
    g_stpwmt_fd = fd;

    int qchip = ioctl(fd, WMT_IOCTL_WMT_QUERY_CHIPID, 0UL);
    printf("[wmt-init] WMT_QUERY_CHIPID -> 0x%x\n", qchip);
    if (qchip > 0)
        chip_id = qchip;

    int ret = ioctl(fd, WMT_IOCTL_WMT_TELL_CHIPID, (unsigned long)chip_id);
    printf("[wmt-init] WMT_TELL_CHIPID(0x%x) -> %d\n", chip_id, ret);

    char cfg_name[256];
    memset(cfg_name, 0, sizeof(cfg_name));
    strncpy(cfg_name, "WMT_SOC.cfg", sizeof(cfg_name) - 1);
    ret = ioctl(fd, WMT_IOCTL_WMT_CFG_NAME, cfg_name);
    printf("[wmt-init] WMT_CFG_NAME(%s) -> %d\n", cfg_name, ret);

    unsigned long stp_mode = ((unsigned long)WMT_FM_COMM << 4) | (unsigned long)STP_BTIF_FULL;
    ret = ioctl(fd, WMT_IOCTL_SET_STP_MODE, stp_mode);
    printf("[wmt-init] SET_STP_MODE(0x%lx) -> %d\n", stp_mode, ret);

    ret = ioctl(fd, WMT_IOCTL_SET_LAUNCHER_KILL, 0UL);
    printf("[wmt-init] SET_LAUNCHER_KILL(0) -> %d\n", ret);

    /* Wait briefly for /dev/wmtWifi to appear */
    if (wait_for_dev("/dev/wmtWifi", 3000) == 0)
        printf("[wmt-init] /dev/wmtWifi is ready\n");
    else
        printf("[wmt-init] WARN: /dev/wmtWifi not present yet\n");

    if (ready_file && ready_file[0]) {
        FILE *fp = fopen(ready_file, "w");
        if (fp) {
            fprintf(fp, "chip=0x%x adie=0x%x pattern=%s pid=%d\n",
                    chip_id, adie_id, pattern, (int)getpid());
            fclose(fp);
        }
    }

    printf("[wmt-init] entering /dev/stpwmt command loop...\n");
    while (!g_stop) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int pr = poll(&pfd, 1, 1000);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "[wmt-init] poll error: %s\n", strerror(errno));
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN))
            continue;

        char cmd[256];
        memset(cmd, 0, sizeof(cmd));
        ssize_t n = read(fd, cmd, sizeof(cmd) - 1);
        if (n <= 0)
            continue;
        cmd[n] = '\0';
        printf("[wmt-init] kernel cmd: '%s'\n", cmd);

        int rc = 0;
        if (strcmp(cmd, "srh_patch") == 0) {
            rc = handle_srh_patch(fd, fw_dir, pattern);
        } else if (strcmp(cmd, "srh_rom_patch") == 0) {
            rc = handle_srh_rom_patch(fd, fw_dir, pattern);
        } else {
            /* e.g. update_patch_version or other notifications */
            rc = 0;
        }

        const char *resp = (rc == 0) ? "ok" : "fail";
        ssize_t wn = write(fd, resp, strlen(resp));
        printf("[wmt-init] reply '%s' (written=%zd)\n", resp, wn);
    }

    printf("[wmt-init] shutting down...\n");
    ioctl(fd, WMT_IOCTL_SET_LAUNCHER_KILL, 1UL);
    close(fd);
    if (ready_file && ready_file[0])
        unlink(ready_file);
    return 0;
}
