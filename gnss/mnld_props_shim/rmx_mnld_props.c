/*
 * Zero-sysroot 64-bit AArch64 Bionic LD_PRELOAD shim for MT6853 mnld.
 *
 * Provides the Android system properties mnld queries during startup
 * (CONSYS driver ready + chip ID 0x6853 + A-die chip ID 0x6631) without
 * needing Android init/property_service.
 */

#include <stdarg.h>

static int my_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int my_strcpy_len(char *dst, const char *src) {
    int n = 0;
    while (src[n]) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
    return n;
}

static const char *lookup_prop(const char *key) {
    if (!key)
        return (const char *)0;
    if (my_strcmp(key, "vendor.connsys.driver.ready") == 0)
        return "yes";
    if (my_strcmp(key, "vendor.service.nvram_init") == 0)
        return "Ready";
    if (my_strcmp(key, "persist.vendor.connsys.chipid") == 0)
        return "0x6853";
    if (my_strcmp(key, "vendor.connsys.adie.chipid") == 0)
        return "0x6631";
    if (my_strcmp(key, "ro.vendor.mtk_gps_support") == 0)
        return "1";
    if (my_strcmp(key, "ro.vendor.mtk_agps_app") == 0)
        return "0";
    if (my_strcmp(key, "persist.vendor.radio.mnl.prop") == 0)
        return "00001001";
    return (const char *)0;
}

int __system_property_get(const char *key, char *value) {
    const char *v;
    if (!value)
        return 0;
    v = lookup_prop(key);
    if (v)
        return my_strcpy_len(value, v);
    value[0] = '\0';
    return 0;
}

int property_get(const char *key, char *value, const char *default_value) {
    const char *v;
    if (!value)
        return 0;
    v = lookup_prop(key);
    if (v)
        return my_strcpy_len(value, v);
    if (default_value)
        return my_strcpy_len(value, default_value);
    value[0] = '\0';
    return 0;
}

static long sys_write(int fd, const char *buf, unsigned long len) {
    register long x0 __asm__("x0") = fd;
    register const char *x1 __asm__("x1") = buf;
    register unsigned long x2 __asm__("x2") = len;
    register long x8 __asm__("x8") = 64; /* __NR_write on arm64 */
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static void put_ch(char *out, int *pos, int max, char c) {
    if (*pos < max - 1)
        out[(*pos)++] = c;
}

static void put_str(char *out, int *pos, int max, const char *s) {
    if (!s) s = "(null)";
    while (*s && *pos < max - 1)
        out[(*pos)++] = *s++;
}

static void put_num(char *out, int *pos, int max, unsigned long v, int base, int neg) {
    char tmp[32];
    int n = 0;
    const char *dig = "0123456789abcdef";
    if (neg) put_ch(out, pos, max, '-');
    if (v == 0) { put_ch(out, pos, max, '0'); return; }
    while (v && n < 31) {
        tmp[n++] = dig[v % (unsigned)base];
        v /= (unsigned)base;
    }
    while (n > 0) put_ch(out, pos, max, tmp[--n]);
}

int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    char buf[512];
    int pos = 0;
    va_list ap;
    if (prio < 6) return 0;
    put_ch(buf, &pos, sizeof(buf), '[');
    put_str(buf, &pos, sizeof(buf), tag ? tag : "mnld");
    put_str(buf, &pos, sizeof(buf), "] ");
    va_start(ap, fmt);
    while (fmt && *fmt && pos < (int)sizeof(buf) - 2) {
        if (*fmt != '%') {
            put_ch(buf, &pos, sizeof(buf), *fmt++);
            continue;
        }
        fmt++;
        while ((*fmt >= '0' && *fmt <= '9') || *fmt == '-' || *fmt == '+' || *fmt == '.' || *fmt == '#')
            fmt++;
        int is_long = 0;
        while (*fmt == 'l') { is_long++; fmt++; }
        if (*fmt == 's') {
            put_str(buf, &pos, sizeof(buf), va_arg(ap, const char *));
        } else if (*fmt == 'd' || *fmt == 'i') {
            long v = is_long ? va_arg(ap, long) : (long)va_arg(ap, int);
            if (v < 0) put_num(buf, &pos, sizeof(buf), (unsigned long)(-v), 10, 1);
            else put_num(buf, &pos, sizeof(buf), (unsigned long)v, 10, 0);
        } else if (*fmt == 'u') {
            unsigned long v = is_long ? va_arg(ap, unsigned long) : (unsigned long)va_arg(ap, unsigned int);
            put_num(buf, &pos, sizeof(buf), v, 10, 0);
        } else if (*fmt == 'x' || *fmt == 'X' || *fmt == 'p') {
            unsigned long v = (*fmt == 'p' || is_long) ? va_arg(ap, unsigned long) : (unsigned long)va_arg(ap, unsigned int);
            put_num(buf, &pos, sizeof(buf), v, 16, 0);
        } else if (*fmt == 'c') {
            put_ch(buf, &pos, sizeof(buf), (char)va_arg(ap, int));
        } else if (*fmt == '%') {
            put_ch(buf, &pos, sizeof(buf), '%');
        } else {
            put_ch(buf, &pos, sizeof(buf), '?');
        }
        if (*fmt) fmt++;
    }
    va_end(ap);
    if (pos == 0 || buf[pos - 1] != '\n')
        put_ch(buf, &pos, sizeof(buf), '\n');
    sys_write(2, buf, (unsigned long)pos);
    return pos;
}

