/*
 * RMX2111 最小 init v6 —— framebuffer 直显 + SD 日志双通道
 *
 * 重要教训（v1-v5 的失败）：
 *   1. CONFIG_VT is not set      -> console=tty0 完全无效
 *   2. pstore 不允许用户 create  -> 不能写 /sys/fs/pstore
 *   3. CONFIG_DEVMEM is not set  -> 不能 /dev/mem 直写
 *   4. /dev/pmsg0 写入无效
 *   5. 原厂 ramdisk 含 Magisk 包装层（overlay.d/sbin/magisk.xz）
 *      Magisk 的 init 会先接管，导致我们的 init 可能不被执行
 *
 * v6 策略：
 *   A. 用【完全纯净】的 ramdisk（排除所有 Magisk 残留）
 *   B. 日志三通道并行：
 *        1) 直接写 framebuffer（视觉可见，最可靠）
 *        2) 写 SD 卡文件（持久化，可事后读）
 *        3) stdout（TWRP 下可见）
 *   C. 每个关键步骤都打点，失败也不退出
 *
 * framebuffer 参数（实测）：
 *   /dev/graphics/fb0  或  /dev/fb0
 *   1088 x 7200 虚拟, 32bpp, stride 4352 (=1088*4)
 *   实际可见区 1088x2400
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <dirent.h>
#include <linux/loop.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <poll.h>

/* ==================== 极简 8x8 字模 ==================== */
/* 只含 A-Z 0-9 和常用符号，够打日志 */
static const unsigned char font8x8[128][8] = {
    /* 用 ASCII 索引，未定义的全 0 */
    ['0']={0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0x00},
    ['1']={0x0C,0x1C,0x0C,0x0C,0x0C,0x0C,0x3F,0x00},
    ['2']={0x3E,0x63,0x03,0x1E,0x30,0x60,0x7F,0x00},
    ['3']={0x3E,0x63,0x03,0x1E,0x03,0x63,0x3E,0x00},
    ['4']={0x06,0x0E,0x1E,0x36,0x66,0x7F,0x06,0x00},
    ['5']={0x7F,0x60,0x7C,0x03,0x03,0x63,0x3E,0x00},
    ['6']={0x1E,0x30,0x60,0x7E,0x63,0x63,0x3E,0x00},
    ['7']={0x7F,0x03,0x06,0x0C,0x18,0x18,0x18,0x00},
    ['8']={0x3E,0x63,0x63,0x3E,0x63,0x63,0x3E,0x00},
    ['9']={0x3E,0x63,0x63,0x3F,0x03,0x06,0x3C,0x00},
    ['A']={0x1C,0x36,0x63,0x63,0x7F,0x63,0x63,0x00},
    ['B']={0x7E,0x63,0x63,0x7E,0x63,0x63,0x7E,0x00},
    ['C']={0x3E,0x63,0x60,0x60,0x60,0x63,0x3E,0x00},
    ['D']={0x7C,0x66,0x63,0x63,0x63,0x66,0x7C,0x00},
    ['E']={0x7F,0x60,0x60,0x7E,0x60,0x60,0x7F,0x00},
    ['F']={0x7F,0x60,0x60,0x7E,0x60,0x60,0x60,0x00},
    ['G']={0x3E,0x63,0x60,0x6F,0x63,0x63,0x3E,0x00},
    ['H']={0x63,0x63,0x63,0x7F,0x63,0x63,0x63,0x00},
    ['I']={0x3F,0x0C,0x0C,0x0C,0x0C,0x0C,0x3F,0x00},
    ['J']={0x03,0x03,0x03,0x03,0x03,0x63,0x3E,0x00},
    ['K']={0x63,0x66,0x6C,0x78,0x6C,0x66,0x63,0x00},
    ['L']={0x60,0x60,0x60,0x60,0x60,0x60,0x7F,0x00},
    ['M']={0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00},
    ['N']={0x63,0x73,0x7B,0x6F,0x67,0x63,0x63,0x00},
    ['O']={0x3E,0x63,0x63,0x63,0x63,0x63,0x3E,0x00},
    ['P']={0x7E,0x63,0x63,0x7E,0x60,0x60,0x60,0x00},
    ['Q']={0x3E,0x63,0x63,0x63,0x6B,0x66,0x3D,0x00},
    ['R']={0x7E,0x63,0x63,0x7E,0x6C,0x66,0x63,0x00},
    ['S']={0x3E,0x63,0x60,0x3E,0x03,0x63,0x3E,0x00},
    ['T']={0x7F,0x0C,0x0C,0x0C,0x0C,0x0C,0x0C,0x00},
    ['U']={0x63,0x63,0x63,0x63,0x63,0x63,0x3E,0x00},
    ['V']={0x63,0x63,0x63,0x63,0x63,0x36,0x1C,0x00},
    ['W']={0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00},
    ['X']={0x63,0x63,0x36,0x1C,0x36,0x63,0x63,0x00},
    ['Y']={0x63,0x63,0x36,0x1C,0x0C,0x0C,0x0C,0x00},
    ['Z']={0x7F,0x03,0x06,0x0C,0x18,0x30,0x7F,0x00},
    [' ']={0,0,0,0,0,0,0,0},
    ['-']={0x00,0x00,0x00,0x3E,0x00,0x00,0x00,0x00},
    ['.']={0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00},
    [':']={0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00},
    ['/']={0x00,0x03,0x06,0x0C,0x18,0x30,0x60,0x00},
    ['=']={0x00,0x00,0x3E,0x00,0x3E,0x00,0x00,0x00},
    ['(']={0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00},
    [')']={0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00},
    ['_']={0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7F},
    [',']={0x00,0x00,0x00,0x00,0x18,0x18,0x30,0x00},
    ['!']={0x0C,0x0C,0x0C,0x0C,0x0C,0x00,0x0C,0x00},
    ['?']={0x3E,0x63,0x03,0x06,0x0C,0x00,0x0C,0x00},
    ['*']={0x00,0x63,0x36,0x1C,0x36,0x63,0x00,0x00},
    ['#']={0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00},
    ['[']={0x3E,0x30,0x30,0x30,0x30,0x30,0x3E,0x00},
    [']']={0x3E,0x06,0x06,0x06,0x06,0x06,0x3E,0x00},
};

/* ==================== framebuffer ==================== */
#define FB_DEV1   "/dev/graphics/fb0"
#define FB_DEV2   "/dev/fb0"
#define FB_W      1088
#define FB_VH     7200           /* 虚拟高度（三缓冲） */
#define FB_H      2400           /* 单屏可见高度 */
#define FB_STRIDE 4352           /* 字节/行 = 1088*4 */
#define FB_SCALE  2              /* 字放大倍数 */
/* 颜色：ARGB8888，必须不透明（A=0xFF），否则全透明看不见 */
#define C_WHITE   0xFFFFFFFFu
#define C_GREEN   0xFF00FF00u
#define C_RED     0xFFFF0000u
#define C_YELLOW  0xFFFFFF00u

static unsigned char *g_fb = NULL;
static size_t g_fb_size = 0;
static int g_fb_x = 20, g_fb_y = 200;     /* 日志起始位置（色块下方） */
static int g_fb_line_h = 8 * FB_SCALE + 6;   /* 行高含间距，避免重叠 */

static int fb_init(void) {
    const char *devs[] = { FB_DEV1, FB_DEV2, NULL };
    int fd = -1;
    for (int i = 0; devs[i]; i++) {
        fd = open(devs[i], O_RDWR);
        if (fd >= 0) break;
    }
    if (fd < 0) return -1;

    g_fb_size = (size_t)FB_STRIDE * FB_VH;   /* 完整映射三缓冲 */
    g_fb = mmap(NULL, g_fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (g_fb == MAP_FAILED) { g_fb = NULL; return -1; }

    /* 不清屏：保留 LK 的 logo，避免让我们误以为"没反应" */
    return 0;
}

/* 当前正在扫描的地址相对第一个 buffer 的偏移（字节）。
 * 由 fb_pick_target() 在每次整屏重绘前探测一次。
 * 写死在 fb0 上是错的：fb0 的虚拟高度 7200 = 3 x 2400，
 * 但 DRM 扫描的不一定是第 0 个，写错位置就是「串口有日志、屏幕没画面」。
 */
static size_t g_fb_off = 0;

/* 是否使用 framebuffer 显示（=没有图形界面时）。
 * 图形模式下 /init 会启动 kms-display 接管 DRM，此时 init 必须完全放手 fb0。 */
static int g_use_fb = 1;

static void fb_putpixel(int x, int y, unsigned int color) {
    if (!g_fb || x < 0 || x >= FB_W || y < 0 || y >= FB_H) return;
    size_t off = (size_t)y * FB_STRIDE + (size_t)x * 4 + g_fb_off;
    if (off + 4 > g_fb_size) return;
    *(unsigned int *)(g_fb + off) = color;
}

/* 探测扫描地址，并在每个候选 buffer 的左上角打标记。
 * 之后屏幕左上角会出现一小块绿色，那就是当前扫描地址 —— 看清它就能确定 fb_pick_target(). */
static void logmsg(const char *fmt, ...);   /* 定义在后面 */

static void fb_pick_target(void) {
    if (!g_fb) return;
    int pri[3] = {0, 1, 2};
    int want = -1;
    FILE *f = fopen("/sys/class/graphics/fb0/pan", "r");
    if (f) { if (fscanf(f, "%d", &want) != 1) want = -1; fclose(f); }
    if (want == 1 || want == 2) { pri[0] = want; pri[1] = 0; pri[2] = 3 - want; }
    g_fb_off = (size_t)pri[0] * FB_H * FB_STRIDE;
    /* 标记 0x11: 每个 buffer 左上角画一块 16x30，最后可见的那个就是真实扫描 buffer */
    for (int b = 0; b < 3; b++)
        for (int j = 0; j < 30; j++)
            for (int i = 0; i < 16; i++) {
                unsigned int *p = (unsigned int *)(
                    g_fb + (size_t)(b * FB_H + j) * FB_STRIDE + (size_t)i * 4);
                *p = 0xFF00FF00 | (unsigned int)b;
            }
    logmsg("FB pick: pan=%d -> off=%zu", want, g_fb_off);
}

static void fb_char(int x, int y, char c, unsigned int color, int scale) {
    unsigned char uc = (unsigned char)c;
    if (uc >= 128) uc = '?';
    const unsigned char *glyph = font8x8[uc];
    for (int row = 0; row < 8; row++) {
        unsigned char bits = glyph[row];
        for (int col = 0; col < 8; col++) {
            if (bits & (0x80 >> col)) {
                for (int dy = 0; dy < scale; dy++)
                    for (int dx = 0; dx < scale; dx++)
                        fb_putpixel(x + col * scale + dx, y + row * scale + dy, color);
            }
        }
    }
}

static void fb_string(int x, int y, const char *s, unsigned int color, int scale) {
    int cx = x;
    for (; *s; s++) {
        fb_char(cx, y, *s, color, scale);
        cx += 8 * scale;
        if (cx > FB_W - 8 * scale) break;
    }
}

/* 判断是否走图形界面模式（由内核 dtb 里的 panel 名推断）。
 * 有 DSI 面板 = 我们要用 DRM/KMS 画界面 = init 必须放手 fb0。
 * 读不到时返回 0（退回 framebuffer 模式，行为与之前一致）。 */
static int gui_mode(void) {
    char buf[256];
    int best = 0;
    for (int i = 0; i < 4; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/sys/class/graphics/fb%d/name", i);
        int fd = open(p, O_RDONLY);
        if (fd < 0) break;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) continue;
        buf[n] = 0;
        /* 内核给 DRM fbdev 模拟层起名形如 "mediatek-drmdrmfb" */
        if (strstr(buf, "drm") || strstr(buf, "drmfb")) best = 1;
    }
    return best;
}

/* ==================== 日志三通道 ==================== */
#define SDMNT     "/mnt/sd"
#define LOGPATH   SDMNT "/miniinit.log"

static int g_logfd = -1;
static int g_usbfd = -1;    /* USB ACM 串口 (ttyGS0)，永远是 O_NONBLOCK */
static int g_line = 0;           /* framebuffer 当前行 */

/* 串口 shell 启动后，主进程必须停止往 stdout/ttyGS0 写，
 * 否则日志会和 shell 的输入输出交错成乱码。 */
static volatile int g_quiet_serial = 0;

/* 串口交互 shell 是否已由后台 waiter 接管（MAP_SHARED，跨 fork 可见）。
 * 一旦 shell 起来，init 就彻底停写 ttyGS0，避免和 shell 抢同一个 tty。 */
static volatile int *g_serial_shell_active = NULL;

/* ==================== 串口非阻塞写 ====================
 * 血泪教训（不插 USB 线开机卡在串口初始化）：
 *
 *   内核 drivers/usb/gadget/function/u_serial.c 的 gs_write_room() 在
 *   port->port_usb == NULL（主机从未对 /dev/ttyACM0 做 SET_CONFIGURATION）
 *   时直接返回 0。此时 n_tty_write()（drivers/tty/n_tty.c，OPOST 路径会先
 *   查 tty_write_room()）拿不到任何空间，又因为文件是阻塞打开，最终在
 *   wait_woken(..., MAX_SCHEDULE_TIMEOUT) 里永久睡眠。
 *
 *   旧代码在 usb_serial_setup() 之后用 open(O_RDWR) 打开 /dev/ttyGS0，
 *   随后每一条 logmsg() 都同步 write() 到它。插着线时主机持有 ACM，有
 *   port_usb，写能排空；不插线时第一次 write 就永久阻塞，整条启动链卡死
 *   在 “USB serial fd=N, logging enabled” 之后。
 *
 * 因此：串口 fd 一律 O_NONBLOCK，写前 poll(POLLOUT, 0)，写不进去就丢弃。
 * 任何情况下都不允许串口阻塞启动流程。
 */
static int serial_write_nb(int fd, const char *buf, size_t n) {
    if (fd < 0 || n == 0) return 0;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    if (poll(&pfd, 1, 0) <= 0) return 0;        /* 无主机 / 无空间：丢弃 */
    if (!(pfd.revents & POLLOUT)) return 0;
    ssize_t r = write(fd, buf, n);              /* O_NONBLOCK：绝不睡眠 */
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
        return -1;                              /* ENODEV/EIO/EPIPE… */
    }
    return (int)r;
}

static int serial_host_attached(int fd) {
    if (fd < 0) return 0;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    return poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLOUT);
}

static void logmsg(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;

    /* 1) stdout —— shell 接管后静默，避免乱码。
     *    注意 stdout 可能被绑到 ttyGS0（switch_root 后的 console），
     *    因此同样先 poll 再写：主机没打开 ACM 时 ttyGS0 的 write_room
     *    恒为 0，直接 write() 会永久睡眠。 */
    if (!g_quiet_serial) {
        char line[300];
        int ln = snprintf(line, sizeof(line), "%s\n", buf);
        if (ln > 0 && serial_host_attached(1))
            serial_write_nb(1, line, (size_t)ln);
    }

    /* 2) framebuffer（绿色字，黑底）。只在使用 framebuffer 的模式下画，
     *    图形模式由 kms-display 接管 DRM，init 再写 fb0 只会撕裂画面。 */
    if (g_fb && g_use_fb) {
        int y = g_fb_y + g_line * g_fb_line_h;
        if (y + 8 * FB_SCALE < FB_H) {
            fb_string(g_fb_x, y, buf, C_GREEN, FB_SCALE);
            g_line++;
        }
    }

    /* 3) SD 文件 */
    if (g_logfd >= 0) {
        write(g_logfd, buf, (size_t)n);
        write(g_logfd, "\n", 1);
        fsync(g_logfd);
    }

    /* 4) USB 串口（若已就绪）。非阻塞 + poll，主机不在时直接丢弃，
     *    绝不阻塞启动流程；shell 接管后由 shell 独占该 tty。 */
    if (g_usbfd >= 0 && !(g_serial_shell_active && *g_serial_shell_active)) {
        char line[300];
        int ln = snprintf(line, sizeof(line), "%s\n", buf);
        if (ln > 0 && serial_write_nb(g_usbfd, line, (size_t)ln) < 0) {
            /* 串口已不可用（拔线后 ENODEV 等）：关闭该日志通道，不再重试 */
            g_usbfd = -1;
        }
    }
}

/* ==================== 工具 ==================== */
static int mkdir_p(const char *path) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    }
    return mkdir(tmp, 0755);
}
static int exists(const char *p) { return access(p, F_OK) == 0; }

static int do_mount(const char *src, const char *dst, const char *fs) {
    int r = mount(src, dst, fs, 0, "");
    logmsg("MOUNT %s %s -> %s : %s", r == 0 ? "OK  " : "FAIL",
           src, fs, r == 0 ? "" : strerror(errno));
    return r;
}



/* ==================== USB ACM gadget ====================
 * 通过 USB 提供串口（CDC-ACM），解决 CONFIG_VT 缺失导致的交互问题。
 *
 * 宿主机侧: /dev/ttyACM0
 * 设备侧:   /dev/ttyGS0
 *
 * 配置方式：configfs
 *   /sys/kernel/config/usb_gadget/g1/
 *     idVendor, idProduct
 *     strings/0x409/{serialnumber,manufacturer,product}
 *     configs/c.1/{MaxPower,bmAttributes,strings/0x409/configuration}
 *     functions/acm.usb0
 *     UDC  <- 绑定控制器名
 *
 * 注意：绑定 UDC 会重新枚举 USB，导致当前连接短暂中断。
 */

#define GADGET_DIR   "/config/usb_gadget/g1"
#define GADGET_CFG   GADGET_DIR "/configs/c.1"
#define GADGET_FUNC  GADGET_DIR "/functions/acm.usb0"
#define GADGET_UDC   GADGET_DIR "/UDC"

static int rndis_setup(void);   /* 前向声明 */

static int write_str(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -errno;          /* 打开失败：返回真实 errno */
    ssize_t n = write(fd, val, strlen(val));
    int e = (n == (ssize_t)strlen(val)) ? 0 : errno;
    close(fd);
    if (e != 0) {
        logmsg("write_str FAIL %s: errno=%d", path, e);
        return -e;
    }
    return 0;
}

static int usb_serial_setup(void) {
    logmsg("USB setup: start");

    /* 1. 挂载 configfs
     *
     * 重要教训：不能挂在 /sys/kernel/config！
     * /sys 是 sysfs，在里面 mkdir 会失败，
     * 导致挂载点不存在 → mount 返回 ENOENT (errno=2)。
     *
     * 改用独立目录 /config，挂好后 configfs 路径变成：
     *   /config/usb_gadget/g1/...
     */
    mkdir_p("/config");
    if (!exists("/config/usb_gadget")) {
        if (mount("none", "/config", "configfs", 0, "") != 0) {
            logmsg("USB configfs mount FAIL errno=%d", errno);
            return -1;
        }
        logmsg("USB configfs mounted at /config");
    } else {
        logmsg("USB configfs already mounted");
    }

    /* 2. 若有旧配置，先解绑并清理 */
    if (exists(GADGET_UDC)) {
        write_str(GADGET_UDC, "");
        logmsg("USB unbound old UDC");
    }

    /* 3. 创建目录结构 */
    /* 逐级创建并验证（configfs 对顺序敏感） */
    if (mkdir(GADGET_DIR, 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir g1 FAIL errno=%d", errno);
    logmsg("USB g1 exists=%d", exists(GADGET_DIR));

    if (mkdir(GADGET_DIR "/strings", 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir strings FAIL errno=%d", errno);
    if (mkdir(GADGET_DIR "/strings/0x409", 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir 0x409 FAIL errno=%d", errno);
    logmsg("USB strings=%d", exists(GADGET_DIR "/strings/0x409"));

    if (mkdir(GADGET_DIR "/configs", 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir configs FAIL errno=%d", errno);
    if (mkdir(GADGET_CFG, 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir c.1 FAIL errno=%d", errno);
    if (mkdir(GADGET_CFG "/strings", 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir c.1/strings FAIL errno=%d", errno);
    if (mkdir(GADGET_CFG "/strings/0x409", 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir c.1/0x409 FAIL errno=%d", errno);
    logmsg("USB configs=%d", exists(GADGET_CFG));

    if (mkdir(GADGET_DIR "/functions", 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir functions FAIL errno=%d", errno);
    logmsg("USB functions dir=%d", exists(GADGET_DIR "/functions"));

    if (mkdir(GADGET_FUNC, 0755) != 0 && errno != EEXIST)
        logmsg("USB mkdir acm.usb0 FAIL errno=%d", errno);
    logmsg("USB acm.usb0=%d", exists(GADGET_FUNC));

    /* 4. 设备描述符 */
    if (write_str(GADGET_DIR "/idVendor",  "0x1d6b") != 0)
        logmsg("USB WARN idVendor write failed");
    if (write_str(GADGET_DIR "/idProduct", "0x0104") != 0)
        logmsg("USB WARN idProduct write failed");
    write_str(GADGET_DIR "/bcdUSB",    "0x0200");
    write_str(GADGET_DIR "/bcdDevice", "0x0100");
    write_str(GADGET_DIR "/bDeviceClass",    "0x00");
    write_str(GADGET_DIR "/bDeviceSubClass", "0x00");
    write_str(GADGET_DIR "/bDeviceProtocol", "0x00");

    write_str(GADGET_DIR "/strings/0x409/serialnumber", "rmx2111-sdboot");
    write_str(GADGET_DIR "/strings/0x409/manufacturer", "Realme");
    write_str(GADGET_DIR "/strings/0x409/product",      "RMX2111 Linux Serial");
    logmsg("USB descriptors set");

    /* 5. 配置描述 */
    write_str(GADGET_CFG "/MaxPower", "500");
    write_str(GADGET_CFG "/strings/0x409/configuration", "ACM Serial");
    write_str(GADGET_CFG "/bmAttributes", "0x80");   /* bus powered */
    logmsg("USB config set");

    /* 6. 链接 ACM 功能到配置
     * configfs 要求相对路径的符号链接
     */
    char link[256];
    snprintf(link, sizeof(link), "%s/acm.usb0", GADGET_CFG);

    if (exists(link)) {
        logmsg("USB acm link exists");
    } else {
        /* configfs 对符号链接目标敏感。按 TWRP 实测成功的做法：
         * 先用【绝对路径】，失败再退到相对路径。
         */
        int ok = 0;
        int e1 = 0, e2 = 0;

        if (symlink(GADGET_FUNC, link) == 0) {
            ok = 1;
            logmsg("USB linked via absolute path");
        } else {
            e1 = errno;
            if (symlink("../../functions/acm.usb0", link) == 0) {
                ok = 1;
                logmsg("USB linked via relative path");
            } else {
                e2 = errno;
            }
        }

        if (!ok) {
            logmsg("USB symlink FAIL abs_errno=%d(%s) rel_errno=%d(%s)",
                   e1, strerror(e1), e2, strerror(e2));
            logmsg("USB link path=%s", link);
            logmsg("USB link func=%s", GADGET_FUNC);
            return -1;
        }
    }

    /* 6.5 RNDIS：必须在绑定 UDC 之前创建，否则需要重新枚举 */
    rndis_setup();

    /* 7. 找可用的 UDC 控制器 */
    DIR *d = opendir("/sys/class/udc");
    if (!d) {
        logmsg("USB /sys/class/udc missing errno=%d", errno);
        return -1;
    }
    char udc[64] = {0};
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(udc, sizeof(udc), "%s", e->d_name);
        break;
    }
    closedir(d);

    if (!udc[0]) {
        logmsg("USB no UDC found");
        return -1;
    }
    logmsg("USB udc candidate: %s", udc);

    /* 8. 绑定 UDC → 触发 USB 重新枚举 */
    int r = write_str(GADGET_UDC, udc);
    if (r != 0) {
        logmsg("USB bind UDC FAIL errno=%d (%s)", -r, strerror(-r));
        logmsg("USB udc path=%s value=%s", GADGET_UDC, udc);
        return -1;
    }
    logmsg("USB bound to %s", udc);

    /* 9. 等 ttyGS0 设备节点出现。
     *    注意：这只是“字符设备节点被 tty 层注册”，与主机是否插着线、
     *    是否打开 /dev/ttyACM0 完全无关；没有 UDC 时最多等 2s 就返回，
     *    绝不阻塞启动。实测 UDC 绑定后节点立刻出现。 */
    for (int i = 0; i < 20; i++) {
        if (exists("/dev/ttyGS0")) {
            logmsg("USB /dev/ttyGS0 ready");
            return 0;
        }
        usleep(100000);
    }
    logmsg("USB ttyGS0 did NOT appear (continue without serial)");
    return -1;
}

/* 失败时的状态快照：把 /config 结构和关键属性都记下来 */
static void usb_dump_state(void) {
    logmsg("--- USB DUMP ---");

    DIR *d = opendir("/config");
    if (!d) { logmsg("USB DUMP /config not mounted"); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        logmsg("USB DUMP /config/%s", e->d_name);
    }
    closedir(d);

    logmsg("USB DUMP g1=%d strings=%d configs=%d cfg=%d func=%d acm=%d",
           exists(GADGET_DIR),
           exists(GADGET_DIR "/strings/0x409"),
           exists(GADGET_DIR "/configs/c.1"),
           exists(GADGET_CFG "/strings/0x409"),
           exists(GADGET_DIR "/functions"),
           exists(GADGET_FUNC));

    /* 读回 idVendor 验证是否写入成功 */
    int fd = open(GADGET_DIR "/idVendor", O_RDONLY);
    if (fd >= 0) {
        char b[32] = {0};
        ssize_t n = read(fd, b, sizeof(b) - 1);
        close(fd);
        if (n > 0) { b[n] = 0; logmsg("USB DUMP idVendor=%s", b); }
    } else {
        logmsg("USB DUMP idVendor read FAIL errno=%d", errno);
    }

    int f2 = open(GADGET_UDC, O_RDONLY);
    if (f2 >= 0) {
        char b2[64] = {0};
        ssize_t n2 = read(f2, b2, sizeof(b2) - 1);
        close(f2);
        if (n2 > 0) { b2[n2] = 0; logmsg("USB DUMP UDC=%s", b2); }
    } else {
        logmsg("USB DUMP UDC read FAIL errno=%d", errno);
    }

    logmsg("USB DUMP ttyGS0=%d", exists("/dev/ttyGS0"));
}



/* ==================== USB RNDIS 网络 ====================
 * 让设备通过 USB 线获得网络访问能力。
 *
 * 架构:
 *   宿主机 (192.168.42.1)  <--USB-->  设备 (192.168.42.2)
 *        │
 *        └─ NAT → 外网
 *
 * 设备侧需要:
 *   1. configfs 创建 rndis.usb0 function
 *   2. 链接到同一个 config（和 acm 共存）
 *   3. 给 usb0 配 IP 和默认路由
 *
 * 宿主机侧需要（用户手动做一次）:
 *   1. 识别新网卡（Linux: usb0/enx*，Windows: 自动）
 *   2. 配置 IP 192.168.42.1/24
 *   3. 开启 IP 转发和 NAT
 */

#define RNDIS_FUNC   GADGET_DIR "/functions/rndis.usb0"
#define RNDIS_LINK   GADGET_CFG "/rndis.usb0"
#define NET_DEV      "rndis0"     /* 实测 MTK 内核创建的名字 */
#define NET_DEV_ALT1 "usb0"       /* 其他内核可能的命名 */

static int rndis_setup(void) {
    logmsg("RNDIS: start");

    /* 1. 创建 rndis function 目录 */
    if (mkdir(RNDIS_FUNC, 0755) != 0 && errno != EEXIST) {
        logmsg("RNDIS mkdir FAIL errno=%d", errno);
        return -1;
    }
    logmsg("RNDIS func=%d", exists(RNDIS_FUNC));

    /* 2. 配置 MAC 地址（可选，避免随机 MAC 导致宿主机识别混乱） */
    write_str(RNDIS_FUNC "/dev_addr", "02:11:22:33:44:55");
    write_str(RNDIS_FUNC "/host_addr", "02:11:22:33:44:66");

    /* 3. 链接到 config */
    if (!exists(RNDIS_LINK)) {
        if (symlink(RNDIS_FUNC, RNDIS_LINK) != 0) {
            int e1 = errno;
            if (symlink("../../functions/rndis.usb0", RNDIS_LINK) != 0) {
                logmsg("RNDIS symlink FAIL %d/%d", e1, errno);
                return -1;
            }
        }
        logmsg("RNDIS linked");
    } else {
        logmsg("RNDIS link exists");
    }

    return 0;
}

/* 自动探测 RNDIS 网络接口名 */
static const char *find_net_dev(void) {
    static const char *cands[] = { "rndis0", "usb0", "usb1", NULL };
    for (int i = 0; cands[i]; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/sys/class/net/%s", cands[i]);
        if (exists(p)) return cands[i];
    }
    return NULL;
}

/* 给 RNDIS 接口配置 IP 和路由 */
static void rndis_config_net(void) {
    logmsg("RNDIS: looking for interface");

    /* 等待接口出现（最多 5 秒） */
    const char *dev = NULL;
    for (int i = 0; i < 50; i++) {
        dev = find_net_dev();
        if (dev) break;
        usleep(100000);
    }
    if (!dev) {
        logmsg("RNDIS: no interface found (tried rndis0/usb0/usb1)");
        return;
    }
    logmsg("RNDIS: found %s", dev);

    /* 用 shell 配置（busybox ip）
     *
     * 教训：绝对不要用 "ip addr flush"！
     * 当接口处于 DOWN 状态时它会挂起，导致后续命令全不执行。
     * 这是设备重启后网络起不来的真正原因。
     *
     * 正确顺序：先 link up，再配 IP，最后加路由。
     */
    char cmd[768];
    snprintf(cmd, sizeof(cmd),
        "ip link set lo up 2>&1; "
        "ip link set %s up 2>&1; "
        "ip addr add 192.168.42.2/24 dev %s 2>&1; "
        "ip route add default via 192.168.42.1 dev %s 2>&1; "
        /* DNS: 宿主机没跑 DNS 服务，必须用公共 DNS */
        "printf 'nameserver 223.5.5.5\\nnameserver 119.29.29.29\\nnameserver 8.8.8.8\\n' > /etc/resolv.conf; "
        "echo '--- carrier ---'; cat /sys/class/net/%s/carrier 2>&1; "
        "echo '--- ip addr ---'; ip addr show %s; "
        "echo '--- ip route ---'; ip route",
        dev, dev, dev, dev, dev);

    pid_t pid = fork();
    if (pid == 0) {
        setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 1);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        int st = 0;
        for (int w = 0; w < 50; w++) {
            if (waitpid(pid, &st, WNOHANG) == pid) break;
            usleep(100000);
        }
        logmsg("RNDIS net config rc=%d", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    }
}

/* ==================== 串口交互 shell ====================
 * 在 switch_root 之后调用。
 *
 * 由于内核无 VT，屏幕不能当终端。但 USB ACM 串口可以！
 * 这里把 /dev/ttyGS0 作为会话终端，启动 busybox sh。
 *
 * 关键技术点：
 *   - 需要 setsid() 让进程成为会话首进程
 *   - 用 TIOCSCTTY 把 ttyGS0 设为控制终端
 *   - dup2 到 0/1/2 后 exec sh
 */

static int serial_shell(const char *tty) {
    logmsg("SERIAL shell waiter on %s", tty);

    /* shell 是否已接管串口：必须跨 fork 可见，用 MAP_SHARED 匿名页 */
    if (!g_serial_shell_active) {
        void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            g_serial_shell_active = (volatile int *)p;
            *g_serial_shell_active = 0;
        }
    }

    /* 取一个非阻塞 fd：既可以让 init 每行日志都“能写就写、写不进就丢”，
     * 也可以作为 shell 出现前的探测句柄。O_NONBLOCK 是硬性要求，见上面
     * serial_write_nb() 的注释。 */
    int fd = g_usbfd;
    if (fd < 0) {
        fd = open(tty, O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd < 0) {
            logmsg("SERIAL open %s FAIL errno=%d", tty, errno);
            return -1;
        }
        g_usbfd = fd;
    }

    /* 早期（ramdisk 阶段）就 fork 一个后台 waiter：
     *   - 主机一直没插：poll 永远等不到 POLLOUT，waiter 只占一个睡眠进程，
     *     PID 1 与 switch_root 完全不受影响（修复“不插线卡串口”）。
     *   - 插着线：立刻拿到 POLLOUT，拉起 busybox sh。
     *   - 开机后再热插线：waiter 一直在等，插上即出 shell。
     *   - shell 因拔线退出：waiter 继续等下一次插线，自动重新给 shell。
     * waiter 绝不阻塞父进程，父进程只 fork 后立即返回。 */
    pid_t pid = fork();
    if (pid < 0) {
        logmsg("SERIAL fork FAIL errno=%d", errno);
        return -1;
    }

    if (pid == 0) {
        /* ---- 后台 waiter ---- */
        setsid();
        for (;;) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, 500);
            if (pr < 0) {
                if (errno == EINTR) continue;
                _exit(0);
            }
            if (pr == 0 || !(pfd.revents & POLLOUT)) {
                if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    /* 设备还在，只是没主机；继续等热插 */
                }
                continue;
            }

            /* 主机已打开 ACM（SET_CONFIGURATION 完成），此时 tty 已 initialized，
             * 用阻塞 fd 打开不会卡（CLOCAL 置位；若仍未就绪，下面还有看门狗）。 */
            int sfd = open(tty, O_RDWR | O_NOCTTY);
            if (sfd < 0) {
                usleep(300000);
                continue;
            }

            if (g_serial_shell_active) *g_serial_shell_active = 1;

            pid_t sh = fork();
            if (sh == 0) {
                setsid();
                dup2(sfd, 0);
                dup2(sfd, 1);
                dup2(sfd, 2);
                if (sfd > 2) close(sfd);
                ioctl(0, TIOCSCTTY, 0);

                setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 1);
                setenv("HOME", "/root", 1);
                setenv("TERM", "vt100", 1);
                setenv("PS1", "\\w # ", 1);
                setenv("SHELL", "/bin/sh", 1);

                {
                    static const char banner[] =
                        "\r\n"
                        "==============================================\r\n"
                        " RMX2111 SD-Boot Linux\r\n"
                        " Root: / (SD card ext4, UFS untouched)\r\n"
                        "==============================================\r\n"
                        "\r\n";
                    (void)write(1, banner, sizeof(banner) - 1);
                }

                execl("/bin/busybox", "sh", "-i", (char *)NULL);
                execl("/bin/busybox", "sh", (char *)NULL);
                _exit(127);
            }

            if (sh > 0) {
                int st = 0;
                /* 等 shell 结束（正常 exit 或拔线 EIO/HUP）再回到等待态 */
                waitpid(sh, &st, 0);
            }
            if (g_serial_shell_active) *g_serial_shell_active = 0;
            close(sfd);          /* 释放阻塞 fd，只剩非阻塞探测 fd */
            usleep(300000);
        }
        _exit(0);
    }

    logmsg("SERIAL waiter pid=%d started (non-blocking)", pid);
    return 0;
}

/* ==================== switch_root ====================
 * 把根切换到 SD 卡上的 rootfs，交出控制权。
 *
 * 关键步骤（少一步都会失败）：
 *   1. 确认 rootfs 存在且有可执行的 shell/init
 *   2. 把 SD 的 rootfs 挂到 /mnt/root（作为新根）
 *   3. 在新根里挂 proc/sys/dev
 *   4. chdir 进去
 *   5. 用 MS_MOVE 把新根移动到 /
 *   6. chroot(".")
 *   7. exec 新 shell/init
 *
 * 注意：必须先 umount 掉旧的 SD 挂载点，否则 MS_MOVE 会 EBUSY。
 */

#define NEWROOT_MNT "/mnt/newroot"


/* ==================== loop 挂载 ext4 镜像 ====================
 * SD 卡是 vfat，不支持权限/符号链接，所以 rootfs 以 ext4 镜像文件的形式存放。
 * 这里用 loop 设备把它挂起来，得到一个真正的 Linux 根。
 *
 * 流程：
 *   1. 找一个空闲 loop 设备
 *   2. open 镜像文件 + open loop 设备
 *   3. ioctl LOOP_SET_FD 绑定
 *   4. mount loop 设备到目标点
 */

#define IMG_PATH      SDMNT "/rootfs.ext4"
#define IMG_MNT       SDMNT "/rootfs"
/* Alpine 镜像：优先级更高（自带 apk/python，能交互） */
#define ALPINE_PATH   SDMNT "/alpine.ext4"
#define ALPINE_MNT    SDMNT "/alpine"

static int loop_mount(const char *img, const char *mnt) {
    if (!exists(img)) {
        logmsg("LOOP image absent %s", img);
        return -1;
    }

    mkdir_p(mnt);

    /* 找空闲 loop 设备 */
    char loopdev[64];
    int lfd = -1;
    for (int i = 0; i < 16; i++) {
        snprintf(loopdev, sizeof(loopdev), "/dev/loop%d", i);
        if (!exists(loopdev)) {
            mknod(loopdev, S_IFBLK | 0600, makedev(7, i));
        }
        lfd = open(loopdev, O_RDWR);
        if (lfd < 0) continue;

        /* 检查是否已被占用 */
        int tf = open(img, O_RDWR);
        if (tf < 0) { close(lfd); lfd = -1; continue; }

        if (ioctl(lfd, LOOP_SET_FD, tf) == 0) {
            close(tf);
            logmsg("LOOP %s <- %s OK", loopdev, img);
            break;
        }
        close(tf);
        close(lfd);
        lfd = -1;
    }

    if (lfd < 0) {
        logmsg("LOOP no free device");
        return -1;
    }

    /* 设只读（可选，暂不加，方便以后写） */

    int r = mount(loopdev, mnt, "ext4", 0, "");
    if (r != 0) {
        logmsg("LOOP mount %s FAIL errno=%d (%s)", loopdev, errno, strerror(errno));
        close(lfd);
        return -1;
    }
    logmsg("LOOP mount OK -> %s", mnt);
    close(lfd);
    return 0;
}

static int switch_root_to(const char *cand) {
    /* cand 形如 /mnt/sd/rootfs，是一个目录 */
    logmsg("SWITCH try %s", cand);

    /* ============================================================
     * 关键：在 chroot 之前就打开 console！
     * chroot 之后 /dev/console 可能不存在（devtmpfs 挂在别处）。
     * 先拿到 fd，chroot 后再 dup2 给 0/1/2，这样 fd 依然有效。
     * ============================================================ */
    int pre_console_fd = -1;
    {
        const char *cons[] = {"/dev/console", "/dev/ttyS0", "/dev/tty", NULL};
        for (int i = 0; cons[i]; i++) {
            pre_console_fd = open(cons[i], O_RDWR);
            if (pre_console_fd >= 0) {
                logmsg("SWITCH pre-open console %s fd=%d", cons[i], pre_console_fd);
                break;
            }
        }
        if (pre_console_fd < 0) {
            logmsg("SWITCH pre-open console FAILED errno=%d", errno);
        }
    }

    if (!exists(cand)) { logmsg("SWITCH absent"); return -1; }

    /* 找可执行的 init / shell
     *
     * 顺序很重要！/init 必须优先于 /bin/sh，
     * 否则 rootfs 里的 /init 永远得不到执行（自启动脚本就失效了）。
     */
    char buf[512];
    const char *rel[] = {"/init", "/sbin/init", "/bin/sh", "/bin/busybox", NULL};
    const char *found = NULL;
    for (int i = 0; rel[i]; i++) {
        snprintf(buf, sizeof(buf), "%s%s", cand, rel[i]);
        if (exists(buf)) { found = rel[i]; break; }
    }
    if (!found) {
        logmsg("SWITCH no shell in rootfs");
        return -1;
    }
    logmsg("SWITCH found %s", found);

    /* 建挂载点并 bind mount */
    mkdir_p(NEWROOT_MNT);
    if (mount(cand, NEWROOT_MNT, NULL, MS_BIND, NULL) != 0) {
        logmsg("SWITCH bind fail errno=%d", errno);
        return -1;
    }
    logmsg("SWITCH bind ok");

    /* 在新根里准备目录并挂伪文件系统 */
    char p1[512], p2[512], p3[512];
    snprintf(p1, sizeof(p1), "%s/proc", NEWROOT_MNT);
    snprintf(p2, sizeof(p2), "%s/sys",  NEWROOT_MNT);
    snprintf(p3, sizeof(p3), "%s/dev",  NEWROOT_MNT);
    mkdir_p(p1); mkdir_p(p2); mkdir_p(p3);
    mount("proc",  p1, "proc",  0, "");
    mount("sysfs", p2, "sysfs", 0, "");
    mount("devtmpfs", p3, "devtmpfs", 0, "");

    /* 关键：卸载 SD 卡，否则无法 MS_MOVE。
     * 但注意：如果 cand 本身就是 loop 挂载点（/mnt/sd/rootfs），
     * 那么 /mnt/sd 之下的内容已经是独立文件系统，直接 umount(/mnt/sd) 会 EBUSY。
     * 顺序：先判断 cand 是否是独立挂载点。
     */
    int cand_is_mount = 0;
    {
        FILE *mf = fopen("/proc/mounts", "r");
        if (mf) {
            char line[512];
            while (fgets(line, sizeof(line), mf)) {
                char mnt[256] = {0};
                if (sscanf(line, "%*s %255s", mnt) == 1) {
                    if (strcmp(mnt, cand) == 0) { cand_is_mount = 1; break; }
                }
            }
            fclose(mf);
        }
    }
    logmsg("SWITCH cand_is_mount=%d", cand_is_mount);

    /* ============================================================
     * 关键修正：MS_MOVE 必须在 umount 之前做！
     *
     * 错误做法（之前的 bug）：
     *   1. bind mount cand -> /mnt/newroot
     *   2. umount(SDMNT)              <- bind 的源消失了
     *   3. mount(newroot, "/", MS_MOVE) -> EINVAL（悬空挂载无法移动）
     *
     * 正确顺序：
     *   1. bind mount（若需要）
     *   2. MS_MOVE 到 /
     *   3. 之后旧的 SD 挂载自然失效，无需手动卸载
     * ============================================================ */

    logmsg("SWITCH MS_MOVE attempt...");

    /* 关键洞察：fd 引用 inode，不依赖路径。
     * 所以【不要关闭】g_logfd —— MS_MOVE/chroot 之后依然能写！
     * 这样能记录 switch 之后的完整过程，是排查的最后手段。
     */
    if (g_logfd >= 0) fsync(g_logfd);

    chdir(NEWROOT_MNT);

    if (mount(NEWROOT_MNT, "/", NULL, MS_MOVE, NULL) == 0) {
        logmsg("SWITCH moved OK");
        chroot(".");
    } else {
        int mverr = errno;
        logmsg("SWITCH MS_MOVE FAIL errno=%d (%s)", mverr, strerror(mverr));
        logmsg("SWITCH fallback: plain chroot");

        /* 回退：不移动根，直接 chroot 到新根。
         * 这仍然可用——进程的根会变成新根，
         * 只是 / 之外仍挂着原 initramfs（不影响使用）。
         */
        chdir(NEWROOT_MNT);
        if (chroot(".") != 0) {
            logmsg("SWITCH chroot FAIL errno=%d", errno);
            return -1;
        }
        logmsg("SWITCH chroot ok (no MS_MOVE)");
    }

    chdir("/");
    logmsg("SWITCH root ready, pwd=/, can access /bin/busybox=%d",
           exists("/bin/busybox"));

    /* ---- 关键：为新 init 准备控制台 ----
     * 内核无 VT（CONFIG_VT not set），所以 /dev/tty0 不存在。
     * 能用的是 /dev/ttyS0（串口）和 /dev/tty（当前进程控制终端）。
     * 但更可靠的是 /dev/console —— 它由内核绑定到 console= 参数指定的设备。
     * 在 chroot 之后、devtmpfs 挂在新根的情况下，/dev/console 应该存在。
     */
    {
        /* 诊断：exec 前记录 fd 和关键设备状态 */
        char fdbuf[256];
        int fdlen = 0;
        for (int fd = 0; fd < 4; fd++) {
            char link[64], tgt[128];
            snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
            ssize_t r = readlink(link, tgt, sizeof(tgt) - 1);
            if (r > 0) { tgt[r] = 0; } else { snprintf(tgt, sizeof(tgt), "?"); }
            fdlen += snprintf(fdbuf + fdlen, sizeof(fdbuf) - fdlen, "fd%d=%s ", fd, tgt);
        }
        logmsg("SWITCH preexec %s", fdbuf);
        logmsg("SWITCH /dev/console=%d /dev/tty=%d /dev/ttyS0=%d",
               exists("/dev/console"), exists("/dev/tty"), exists("/dev/ttyS0"));
    }

    /* 把控制台挂到 fd 0/1/2 */
    if (pre_console_fd >= 0) {
        /* 用 chroot 前打开的 fd，最可靠 */
        dup2(pre_console_fd, 0);
        dup2(pre_console_fd, 1);
        dup2(pre_console_fd, 2);
        if (pre_console_fd > 2) close(pre_console_fd);
        logmsg("SWITCH console bound from pre-opened fd");
    } else {
        /* 兜底：在新根里再找一次 */
        const char *cons[] = {"/dev/console", "/dev/ttyS0", "/dev/tty", NULL};
        int cfd = -1;
        for (int i = 0; cons[i]; i++) {
            cfd = open(cons[i], O_RDWR);
            if (cfd >= 0) { logmsg("SWITCH console <- %s", cons[i]); break; }
        }
        if (cfd >= 0) {
            dup2(cfd, 0); dup2(cfd, 1); dup2(cfd, 2);
            if (cfd > 2) close(cfd);
        } else {
            logmsg("SWITCH WARNING: no console, init may fail");
        }
    }

    /* 为 init 准备最小环境变量 */
    setenv("PATH", "/sbin:/usr/sbin:/bin:/usr/bin", 1);
    setenv("HOME", "/root", 1);
    setenv("TERM", "linux", 1);

    /* ==== 关键：如果 USB 串口可用，在串口上开交互 shell ====
     * 这比 exec init 更有用：屏幕无 VT，但串口可以交互。
     * serial_shell() 只 fork 一个后台 waiter，父进程立即返回，绝不阻塞；
     * serial_ok 表示“此刻主机是否已经打开 ACM”（决定 busybox 路径是否
     * 还需要 autorun 兜底），而不是“waiter 是否已启动”。
     */
    int serial_ok = 0;
    if (exists("/dev/ttyGS0")) {
        serial_ok = (serial_shell("/dev/ttyGS0") == 0) &&
                    serial_host_attached(g_usbfd);
        logmsg("SWITCH serial waiter up=%d host_attached=%d",
               exists("/dev/ttyGS0") ? 1 : 0, serial_ok);
    } else {
        logmsg("SWITCH no /dev/ttyGS0, skip serial shell");
    }

    logmsg("SWITCH exec %s", found);

    /* ============================================================
     * 关键：如果目标是 /bin/busybox，必须传子命令 "init"！
     *
     * 错误做法（导致 bootloop）：
     *   execl("/bin/busybox", "/bin/busybox", NULL);
     *   => busybox 把自己当 argv[0]="busybox"
     *   => 打印 usage 后立刻 exit
     *   => PID 1 退出 => 内核 panic/reboot
     *
     * 正确做法：
     *   execl("/bin/busybox", "init", NULL);
     *   => busybox 以 init applet 运行，常驻 PID 1
     * ============================================================ */

    /* ============================================================
     * 自动执行模式（autorun）
     *
     * 背景：本机内核 CONFIG_VT is not set，
     *       屏幕键盘的按键事件没有 tty 消费，无法做交互式 shell。
     *
     * 方案：不 exec init，改为 fork 子进程执行诊断脚本，
     *       把输出收集起来，由父进程（PID 1）画到 framebuffer。
     *       这样既能看到 rootfs 真的在跑，又保持 PID 1 存活。
     * ============================================================ */

    /* 判断是否是 busybox 系（Alpine 的 /bin/sh 是 busybox 软链） */
    int is_busybox = (strcmp(found, "/bin/busybox") == 0);
    if (!is_busybox && strcmp(found, "/bin/sh") == 0) {
        /* 检查 /bin/sh 是否指向 busybox */
        char lbuf[128] = {0};
        ssize_t ln = readlink("/bin/sh", lbuf, sizeof(lbuf) - 1);
        if (ln > 0) {
            lbuf[ln] = 0;
            if (strstr(lbuf, "busybox")) is_busybox = 1;
        }
        logmsg("SWITCH /bin/sh -> %s (busybox=%d)", ln > 0 ? lbuf : "?", is_busybox);
    }

    if (is_busybox) {
        /* 已经尝试过启动串口 shell（见上面 serial_shell 调用）
         * 如果串口 shell 起不来，才用 autorun 兜底显示诊断信息。
         */
        if (serial_ok) {
            logmsg("SWITCH serial shell active, skip autorun");
            goto pid1_hold;
        }
        logmsg("SWITCH autorun mode: fork + capture output");

        int pipefd[2];
        if (pipe(pipefd) != 0) {
            logmsg("SWITCH pipe fail errno=%d", errno);
        } else {
            pid_t child = fork();
            if (child == 0) {
                /* 子进程：执行 autorun 脚本，输出走管道 */
                close(pipefd[0]);
                dup2(pipefd[1], 1);
                dup2(pipefd[1], 2);
                /* stdin 给 /dev/null，避免阻塞 */
                int dn = open("/dev/null", O_RDONLY);
                if (dn >= 0) { dup2(dn, 0); if (dn > 2) close(dn); }
                close(pipefd[1]);

                setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 1);
                setenv("HOME", "/root", 1);

                /* 执行 autorun 脚本（若存在），否则跑内置诊断 */
                if (exists("/etc/autorun.sh")) {
                    execl("/bin/busybox", "sh", "/etc/autorun.sh", (char *)NULL);
                }
                /* 内置诊断套件 */
                execl("/bin/busybox", "sh", "-c",
                    "echo '=== RMX2111 SD-Boot ==='; "
                    "echo; "
                    "echo '[kernel]'; "
                    "cat /proc/version; "
                    "echo; "
                    "echo '[root filesystem]'; "
                    "mount | grep ' / '; "
                    "echo; "
                    "echo '[disk usage]'; "
                    "df -h / 2>/dev/null; "
                    "echo; "
                    "echo '[busybox]'; "
                    "/bin/busybox | head -2; "
                    "echo; "
                    "echo '[applet count]'; "
                    "/bin/busybox --list | wc -l; "
                    "echo; "
                    "echo '[proc/sys mounted]'; "
                    "ls /proc/version /sys/kernel 2>/dev/null | head -3; "
                    "echo; "
                    "echo '[write test]'; "
                    "echo hello > /tmp/t.txt && cat /tmp/t.txt && rm -f /tmp/t.txt; "
                    "echo; "
                    "echo '=== DONE ==='; "
                    "sleep 3600",
                    (char *)NULL);

                _exit(127);
            }

            /* 父进程：读管道，把输出画到屏幕 */
            close(pipefd[1]);
            logmsg("SWITCH child pid=%d, capturing output", child);

            /* 最多收集 200 行 */
            char line[256];
            int nline = 0, pos = 0;
            char ch;
            ssize_t r;

            /* 清屏，然后从顶部重新布局 autorun 输出
             * （之前的日志已完成使命，覆盖掉让结果更清晰）
             */
            if (g_fb && g_use_fb) {
                /* 先探测扫描地址，再整体清屏（三个 buffer 尺寸完全一致，可一次清空） */
                fb_pick_target();
                memset(g_fb, 0, g_fb_size);
                /* 顶部标题 */
                fb_string(20, 40, "RMX2111 SD-BOOT", C_WHITE, 5);
                fb_string(20, 100, "AUTORUN RESULT", C_WHITE, 4);
                /* 分隔线 */
                for (int xx = 20; xx < 420; xx++) fb_putpixel(xx, 145, C_GREEN);
            }
            g_line = 0;
            g_fb_y = 170;

            while ((r = read(pipefd[0], &ch, 1)) == 1 && nline < 200) {
                if (ch == '\n' || pos >= (int)sizeof(line) - 1) {
                    line[pos] = 0;
                    if (line[0]) {
                        /* 直接画到 framebuffer */
                        int y = g_fb_y + nline * g_fb_line_h;
                        if (y + 8 * FB_SCALE < FB_H) {
                            fb_string(g_fb_x, y, line, C_GREEN, FB_SCALE);
                        }
                        nline++;
                    }
                    pos = 0;
                } else if (ch != '\r') {
                    line[pos++] = ch;
                }
            }
            close(pipefd[0]);
            logmsg("SWITCH captured %d lines", nline);
        }
    } else {
        logmsg("SWITCH exec %s (direct)", found);
        execl(found, found, (char *)NULL);
    }

pid1_hold:
    /* PID 1 保活：绝不退出 */
    logmsg("SWITCH PID1 holding");
    for (;;) {
        sleep(60);
    }

    logmsg("SWITCH exec FAILED errno=%d", errno);

    /* 兜底：绝不让 PID 1 退出（会导致内核 panic）
     * 进入死循环，保持心跳，方便人工排查 */
    logmsg("SWITCH entering safe loop to prevent PID1 exit");
    for (;;) sleep(10);

    return -1;
}

int main(void) {
    /* ============================================================
     * 先占住 fd 0/1/2！
     *
     * 内核启动 init 时，如果 console= 无效（CONFIG_VT not set），
     * 0/1/2 可能是关闭状态。此时任何 open() 都会拿到 0/1/2，
     * 导致后续的 fd 管理完全错乱（曾导致 g_logfd 被 console 抢占）。
     *
     * 先用 /dev/null 占位，之后再 dup2 到真正的 console。
     * ============================================================ */
    mkdir_p("/dev");
    {
        mknod("/dev/null", S_IFCHR|0666, makedev(1,3));
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            if (dn != 0) dup2(dn, 0);
            if (dn != 1) dup2(dn, 1);
            if (dn != 2) dup2(dn, 2);
            if (dn > 2) close(dn);
        }
    }

    /* ==== 第0步：devtmpfs 必须先挂，否则没有任何设备节点 ====
     * 教训：initramfs 阶段 /dev 是空的（ramdisk 里只有目录），
     *       必须挂 devtmpfs 或手动 mknod，才能访问 fb/mmc 等设备。
     */
    mkdir_p("/dev");
    int devtmpfs_ok = (mount("devtmpfs", "/dev", "devtmpfs", 0, "") == 0);

    /* 关键：只有 devtmpfs 失败时才手动 mknod。
     * 若 devtmpfs 成功，节点由内核按真实设备号创建，绝对不能覆盖！
     * （v7 的 bug：devtmpfs 已建好节点，我们 mknod 返回 EEXIST 无害，
     *   但如果内核还没枚举完 SD，我们的假节点会让 mount 失败）
     */
    if (!devtmpfs_ok) {
        mkdir_p("/dev/graphics");
        mknod("/dev/graphics/fb0", S_IFCHR|0660, makedev(29, 0));
        mknod("/dev/fb0", S_IFCHR|0660, makedev(29, 0));
        mknod("/dev/null", S_IFCHR|0666, makedev(1,3));
        mknod("/dev/mmcblk0", S_IFBLK|0600, makedev(179,0));
        mknod("/dev/mmcblk0p1", S_IFBLK|0600, makedev(179,1));
    }

    /* ==== 第一步：framebuffer（视觉通道）==== */
    /* 图形模式下 DRM 会说它是 DSI 面板；fb0 只是 DRM 的 fbdev 模拟层，
     * 由 kms-display 独占接管，init 不能再去写它（否则撕裂 + 探测标记被覆盖）。 */
    g_use_fb = !gui_mode();
    int fb_ok = g_use_fb ? (fb_init() == 0) : 0;

    /* framebuffer 可用则立刻显示 */
    if (fb_ok) {
        /* 醒目标题：白色大字，放大 8 倍，位置靠上 */
        fb_string(20, 40, "MINI INIT V8", C_WHITE, 5);
        /* 红色参考块：证明像素写入生效 */
        for (int yy = 100; yy < 130; yy++)
            for (int xx = 20; xx < 300; xx++)
                fb_putpixel(xx, yy, C_RED);
        /* 绿色参考块 */
        for (int yy = 140; yy < 170; yy++)
            for (int xx = 20; xx < 300; xx++)
                fb_putpixel(xx, yy, C_GREEN);
    }

    logmsg("==================");
    logmsg("MINIINIT v6 RUNNING");
    logmsg("fb=%d pid1?", fb_ok);

    mknod("/dev/mmcblk0p2", S_IFBLK|0600, makedev(179,2));
    logmsg("devnodes ready");

    /* ==== 伪文件系统 ==== */
    mkdir_p("/proc"); mkdir_p("/sys"); mkdir_p("/mnt"); mkdir_p(SDMNT);
    do_mount("proc", "/proc", "proc");
    do_mount("sysfs", "/sys", "sysfs");

    /* ==== 内核信息 ==== */
    {
        FILE *f = fopen("/proc/version", "r");
        if (f) {
            char b[128] = {0};
            if (fgets(b, sizeof(b), f)) { b[60] = 0; logmsg("UNAME %s", b); }
            fclose(f);
        }
    }

    /* ==== SD 卡 ==== */
    logmsg("--- SD PROBE ---");
    logmsg("devtmpfs_ok=%d", devtmpfs_ok);

    /* 等待 SD 设备节点与分区表就绪（驱动异步探测，可能晚于 init；
     * /dev/mmcblk0 出现后内核仍需短暂时间扫分区表创建 mmcblk0p1，避免竞态） */
    for (int w = 0; w < 40; w++) {
        if (exists("/dev/mmcblk0p1")) break;
        if (exists("/dev/mmcblk0")) {
            for (int p = 0; p < 20; p++) {
                if (exists("/dev/mmcblk0p1")) break;
                usleep(100000);
            }
            break;
        }
        if (w % 10 == 0) logmsg("wait mmcblk0 %d", w);
        usleep(250000);
    }

    int sd = 0;
    const char *devs[] = {"/dev/mmcblk0p1", "/dev/mmcblk0", "/dev/mmcblk0p2", NULL};
    const char *fss[]  = {"vfat", "ext4", "auto", NULL};
    for (int i = 0; devs[i] && !sd; i++) {
        if (!exists(devs[i])) { logmsg("absent %s", devs[i]); continue; }
        for (int j = 0; fss[j] && !sd; j++)
            if (do_mount(devs[i], SDMNT, fss[j]) == 0) sd = 1;
    }
    logmsg("SD RESULT %d", sd);

    /* ==== 立刻重定向日志到 SD ==== */
    if (sd) {
        g_logfd = open(LOGPATH, O_WRONLY|O_CREAT|O_APPEND, 0644);
        /* 安全：若拿到 <=2 的 fd，主动提升，避免与 stdio 冲突 */
        if (g_logfd >= 0 && g_logfd <= 2) {
            int higher = fcntl(g_logfd, F_DUPFD, 3);
            if (higher >= 0) { close(g_logfd); g_logfd = higher; }
        }
        logmsg("LOGFILE %s rc=%d", LOGPATH, g_logfd);
        /* 列出内容 */
        DIR *d = opendir(SDMNT);
        if (d) {
            struct dirent *e; int cnt = 0;
            while ((e = readdir(d)) && cnt < 8) {
                if (e->d_name[0]=='.') continue;
                logmsg("  %s", e->d_name); cnt++;
            }
            closedir(d);
        }
    }

    /* ==== USB ACM 串口 ====
     * 这是解决 CONFIG_VT 缺失的关键：屏幕不能当终端，但 USB 可以。
     * 宿主机 /dev/ttyACM0 <-> 设备 /dev/ttyGS0
     *
     * 注意：O_NONBLOCK 是硬性要求。没有主机打开 /dev/ttyACM0 时，内核
     * gs_write_room() 返回 0，阻塞写会永久睡眠（见 serial_write_nb 注释）。
     */
    logmsg("--- USB SERIAL ---");
    if (usb_serial_setup() == 0) {
        g_usbfd = open("/dev/ttyGS0", O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (g_usbfd >= 0) {
            logmsg("USB serial fd=%d (nonblock), logging enabled", g_usbfd);
            /* 放宽 ttyGS0 权限，便于后续调试 */
            chmod("/dev/ttyGS0", 0666);
            /* 告诉用户怎么连；主机没打开 ACM 时这行会被安全丢弃 */
            static const char usb_banner[] =
                "\r\n"
                "=====================================\r\n"
                " RMX2111 SD-Boot - USB Serial\r\n"
                " Host: /dev/ttyACM0 @ 115200\r\n"
                "=====================================\r\n";
            serial_write_nb(g_usbfd, usb_banner, sizeof(usb_banner) - 1);
        } else {
            logmsg("USB ttyGS0 open FAIL errno=%d", errno);
        }
    } else {
        logmsg("USB serial setup FAILED, continue without it");
        usb_dump_state();
    }

    /* RNDIS 网络配置
     *
     * 注意：这里不能调用 rndis_config_net()！
     * 此时根还是 ramdisk，里面只有 /init，没有 /bin/sh，
     * execl("/bin/sh", ...) 必然失败，返回 rc=127。
     *
     * 网络配置已移到 Alpine 的 /init 脚本里（switch_root 之后执行）。
     */

    /* ==== 尝试切换到 SD 卡上的 rootfs ==== */
    logmsg("--- ROOTFS ---");

    /* 详细诊断：确认 SD 挂载状态和镜像可见性 */
    logmsg("DIAG sd=%d", sd);
    logmsg("DIAG SDMNT=%d alp=%d img=%d",
           exists(SDMNT), exists(ALPINE_PATH), exists(IMG_PATH));
    if (sd) {
        DIR *dd = opendir(SDMNT);
        if (dd) {
            struct dirent *de; int c = 0;
            while ((de = readdir(dd)) && c < 6) {
                if (de->d_name[0] == '.') continue;
                logmsg("DIAG entry: %s", de->d_name);
                c++;
            }
            closedir(dd);
        } else {
            logmsg("DIAG opendir %s FAIL errno=%d", SDMNT, errno);
        }
    }

    /* 优先：若是 ext4 镜像文件，先 loop 挂载 */
    /* 优先尝试 Alpine 镜像（功能更全） */
    /* 关键：不先用 exists() 判断，直接尝试挂载。
     * 因为 vfat 的大文件在某些情况下 stat 会失败，但 open 可以成功。
     */
    if (sd) {
        logmsg("TRY Alpine %s (exists=%d)", ALPINE_PATH, exists(ALPINE_PATH));
        int ar = loop_mount(ALPINE_PATH, ALPINE_MNT);
        logmsg("ALPINE diag: rc=%d mnt=%d bin=%d sh=%d",
               ar, exists(ALPINE_MNT),
               exists(ALPINE_MNT "/bin"),
               exists(ALPINE_MNT "/bin/sh"));
    }

    if (sd && exists(IMG_PATH)) {
        logmsg("found image %s", IMG_PATH);
        int lr = loop_mount(IMG_PATH, IMG_MNT);
        /* 诊断：loop 挂载后立即检查关键路径 */
        logmsg("LOOP diag: rc=%d mnt=%d bin=%d busybox=%d",
               lr,
               exists(IMG_MNT),
               exists(IMG_MNT "/bin"),
               exists(IMG_MNT "/bin/busybox"));
        /* 若能打开目录，列出前几项 */
        DIR *ld = opendir(IMG_MNT);
        if (ld) {
            struct dirent *e; int c = 0;
            while ((e = readdir(ld)) && c < 6) {
                if (e->d_name[0] == '.') continue;
                logmsg("LOOP root: %s", e->d_name);
                c++;
            }
            closedir(ld);
        } else {
            logmsg("LOOP opendir FAIL errno=%d", errno);
        }
    }

    /* ==== 自检：在 switch_root 之前，先验证 busybox 能否运行 ==== */
    if (sd && exists(IMG_MNT "/bin/busybox")) {
        logmsg("SELFTEST busybox exists, forking...");
        pid_t p = fork();
        if (p == 0) {
            /* 子进程：把 busybox 的输出重定向到 SD 上的文件 */
            int f = open(SDMNT "/busybox_test.txt", O_WRONLY|O_CREAT|O_TRUNC, 0644);
            if (f >= 0) { dup2(f, 1); dup2(f, 2); if (f > 2) close(f); }
            execl(IMG_MNT "/bin/busybox", "busybox", "echo", "BUSYBOX_EXEC_OK", (char*)NULL);
            _exit(127);
        } else if (p > 0) {
            int st = 0;
            for (int w = 0; w < 20; w++) {
                pid_t r = waitpid(p, &st, WNOHANG);
                if (r == p) break;
                usleep(100000);
            }
            logmsg("SELFTEST rc=%d exited=%d status=0x%x",
                   st, WIFEXITED(st), WEXITSTATUS(st));
        } else {
            logmsg("SELFTEST fork failed errno=%d", errno);
        }
    }

    if (sd) {
        const char *cands[] = { ALPINE_MNT, IMG_MNT, SDMNT "/rootfs", SDMNT "/linux", NULL };
        for (int i = 0; cands[i]; i++) {
            logmsg("probe %s = %d", cands[i], exists(cands[i]));
            if (exists(cands[i])) {
                if (switch_root_to(cands[i]) == 0) {
                    /* 不会返回 */
                    break;
                }
            }
        }
        logmsg("no usable rootfs");
    } else {
        logmsg("SD not mounted, skip rootfs");
    }

    /* ==== 兜底：显示继续运行 ==== */
    logmsg("--- HEARTBEAT ---");
    for (int i = 0; ; i++) {
        if (i % 20 == 0) logmsg("HB %d", i);
        sleep(3);
    }
    return 0;
}
