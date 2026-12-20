/*
 * rmx_vpud_props.c - Tiny 32-bit ARM Bionic LD_PRELOAD property shim for MT6853 vpud.
 *
 * Overrides Android system properties read by vpud / libvpud_vcodec.so / libvcodecdrv.so
 * when running on Debian 12 without Android init/property_service:
 *   - vendor.mtk.vdec.frame.layout.debug = "1"
 *   - vendor.mtk.vdec.frame.layout.mode  = "0"  (disable UFO compression -> M21S uncompressed MM21)
 *   - ro.vendor.mediatek.platform / ro.board.platform / ro.hardware = "mt6853"
 *
 * Compiled with -nostdlib -shared -fPIC (zero libc header/sysroot dependency).
 */

static int my_strcmp(const char *a, const char *b) {
    if (!a || !b) return 1;
    while (*a && *a == *b) { a++; b++; }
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

#ifndef RMX_LAYOUT_MODE_STR
#define RMX_LAYOUT_MODE_STR "0"
#endif

static const char *lookup_prop(const char *key) {
    if (!key) return (const char *)0;
    if (my_strcmp(key, "vendor.mtk.vdec.frame.layout.debug") == 0) return "0";
    if (my_strcmp(key, "vendor.mtk.vdec.frame.layout.mode") == 0)  return RMX_LAYOUT_MODE_STR;
    if (my_strcmp(key, "ro.vendor.mediatek.platform") == 0)        return "mt6853";
    if (my_strcmp(key, "ro.board.platform") == 0)                  return "mt6853";
    if (my_strcmp(key, "ro.hardware") == 0)                        return "mt6853";
    return (const char *)0;
}

int __system_property_get(const char *name, char *value) {
    const char *v = lookup_prop(name);
    if (v && value) {
        return my_strcpy_len(value, v);
    }
    if (value) value[0] = '\0';
    return 0;
}

int property_get(const char *key, char *value, const char *default_value) {
    const char *v = lookup_prop(key);
    if (v && value) {
        return my_strcpy_len(value, v);
    }
    if (default_value && value) {
        return my_strcpy_len(value, default_value);
    }
    if (value) value[0] = '\0';
    return 0;
}
