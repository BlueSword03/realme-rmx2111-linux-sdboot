#!/bin/sh
# RMX2111 Alpine boot script (runs after init.c switch_root / MS_MOVE).
#
# Two boot modes:
#   root on SD (default)  - everything is read from the ext4 image on the SD
#   RAM mode              - the whole rootfs is copied to tmpfs first
#                           (SD does ~5MB/s, tmpfs does GB/s; costs ~25s at boot)
#
# Toggle with a file on the Alpine volume:  /ram-root-on
# Force SD mode once via kernel cmdline:    rmx2111.noram=1

RAMPATH=/mnt/.ramroot

echo ""
echo "==========================================="
echo "  RMX2111 SD-Boot - Alpine Linux"
echo "==========================================="
echo ""

# ---- USB RNDIS network (must run after switch_root: /bin/sh and ip exist here) ----
if [ -e /sys/class/net/rndis0 ] || [ -e /sys/class/net/usb0 ]; then
    ip link set lo up 2>/dev/null
    for d in rndis0 usb0; do
        [ -e "/sys/class/net/$d" ] || continue
        ip link set "$d" up 2>/dev/null
        ip addr add 192.168.42.2/24 dev "$d" 2>/dev/null
        ip route add default via 192.168.42.1 2>/dev/null
        echo "[net] $d configured"
    done
    printf 'nameserver 223.5.5.5\nnameserver 119.29.29.29\nnameserver 8.8.8.8\n' > /etc/resolv.conf
fi

# ---- Graphics stack ----
# kms-display grabs the CRTC; it must never exit. start-gui is idempotent.
if grep -q 'rmx2111.noram=1' /proc/cmdline 2>/dev/null; then
    echo "[ram] disabled by cmdline"
elif [ -e /ram-root-on ]; then
    echo "[ram] tmpfs root enabled"
else
    echo "[ram] SD root (touch /ram-root-on to switch)"
fi

if [ -f /sbin/start-gui ]; then
    mkdir -p /tmp
    /sbin/start-gui
else
    echo "[gui] /sbin/start-gui missing"
fi