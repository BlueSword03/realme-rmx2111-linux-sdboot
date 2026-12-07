#!/system/bin/sh
# ============================================================================
# RMX2111 Boot-Switch (Android Side, Magisk Root)
# Installed at: /data/local/boot-switch/boot-switch.sh
#
# Safely switches the 32 MiB `boot` partition between Android 13 (KVM+Magisk)
# and SD-Boot Debian 12 (Phosh) with strict pre-flash & post-flash readback
# SHA256 verification.
#
# Usage:
#   boot-switch.sh status [--kv]
#   boot-switch.sh verify
#   boot-switch.sh to-linux [--no-reboot] [--force]
#   boot-switch.sh to-android [--no-reboot]
#   boot-switch.sh backup-android
#   boot-switch.sh sync-from-sd
# ============================================================================

set -u
export PATH="/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/vendor/bin:/sbin"

DATA_DIR="${BOOT_SWITCH_DIR:-/data/local/boot-switch}"
BOOT_PART_BYTES=33554432
DD_BS=4194304
LOCK_DIR="$DATA_DIR/.lock"
HAVE_LOCK=0

log()  { printf '[boot-switch] %s\n' "$*"; }
err()  { printf '[boot-switch] ERROR: %s\n' "$*" >&2; }
die()  { err "$*"; exit 1; }

cleanup() {
    if [ "$HAVE_LOCK" = "1" ]; then
        rm -rf "$LOCK_DIR" 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

need_root() {
    if [ "$(id -u)" != "0" ]; then
        die "Must run as root (uid=$(id -u))"
    fi
}

acquire_lock() {
    mkdir -p "$DATA_DIR" || die "Cannot create $DATA_DIR"
    if mkdir "$LOCK_DIR" 2>/dev/null; then
        printf '%s\n' "$$" > "$LOCK_DIR/pid"
        HAVE_LOCK=1
        return 0
    fi
    if [ -r "$LOCK_DIR/pid" ]; then
        old_pid="$(cat "$LOCK_DIR/pid" 2>/dev/null || true)"
        if [ -n "$old_pid" ] && ! kill -0 "$old_pid" 2>/dev/null; then
            rm -rf "$LOCK_DIR" 2>/dev/null || true
            if mkdir "$LOCK_DIR" 2>/dev/null; then
                printf '%s\n' "$$" > "$LOCK_DIR/pid"
                HAVE_LOCK=1
                return 0
            fi
        fi
    fi
    die "Another boot-switch operation is already running ($LOCK_DIR)"
}

file_size() {
    stat -c %s "$1" 2>/dev/null || wc -c < "$1" | tr -d ' \t\r\n'
}

sha256_of() {
    sha256sum "$1" 2>/dev/null | awk '{print $1}'
}

expected_sha() {
    fname="$1"
    sums="$DATA_DIR/SHA256SUMS"
    [ -r "$sums" ] || return 1
    awk -v f="$fname" '$2 == f || $2 == ("*" f) { print $1; exit }' "$sums"
}

check_magic() {
    m="$(dd if="$1" bs=8 count=1 2>/dev/null)"
    [ "$m" = "ANDROID!" ]
}

# Dynamically discover the `boot` partition via sysfs PARTNAME=boot
find_boot_dev() {
    found=""
    count=0
    for u in /sys/class/block/*/uevent; do
        [ -r "$u" ] || continue
        if grep -qx 'PARTNAME=boot' "$u" 2>/dev/null; then
            bdir="${u%/uevent}"
            bname="${bdir##*/}"
            found="$bname"
            count=$((count + 1))
        fi
    done

    [ "$count" -eq 1 ] || die "Expected exactly 1 PARTNAME=boot block device, found $count"

    dev="/dev/block/$found"
    [ -b "$dev" ] || die "Block device missing: $dev"

    # Cross-check Android by-name symlink if present
    if [ -L /dev/block/by-name/boot ]; then
        byname="$(readlink -f /dev/block/by-name/boot 2>/dev/null || true)"
        if [ -n "$byname" ] && [ "$byname" != "$dev" ]; then
            die "Mismatch: sysfs PARTNAME=boot is $dev but /dev/block/by-name/boot -> $byname"
        fi
    fi

    sectors="$(cat "/sys/class/block/$found/size" 2>/dev/null || echo 0)"
    size_bytes=$((sectors * 512))
    if [ "$size_bytes" -ne "$BOOT_PART_BYTES" ]; then
        die "Partition $dev size is $size_bytes bytes, expected exact $BOOT_PART_BYTES bytes"
    fi

    printf '%s\n' "$dev"
}

check_sdcard() {
    SD_HW="absent"
    SD_ROOTFS="unknown"
    SD_ROOTFS_PATH=""
    if [ -d /sys/block/mmcblk0 ]; then
        SD_HW="present"
        mounted_any=0
        for d in /mnt/media_rw/*; do
            [ -d "$d" ] || continue
            mounted_any=1
            if [ -f "$d/alpine.ext4" ]; then
                SD_ROOTFS="found"
                SD_ROOTFS_PATH="$d/alpine.ext4"
                break
            fi
        done
        if [ "$SD_ROOTFS" != "found" ]; then
            if [ "$mounted_any" = "1" ]; then
                SD_ROOTFS="missing"
            else
                SD_ROOTFS="not_mounted"
            fi
        fi
    fi
}

verify_image() {
    fname="$1"
    fpath="$DATA_DIR/$fname"
    [ -f "$fpath" ] || { err "Image missing: $fpath"; return 1; }

    sz="$(file_size "$fpath")"
    if [ "$sz" -ne "$BOOT_PART_BYTES" ]; then
        err "$fname size=$sz, expected exact $BOOT_PART_BYTES (32 MiB)"
        return 1
    fi

    if ! check_magic "$fpath"; then
        err "$fname does not start with ANDROID! magic"
        return 1
    fi

    exp="$(expected_sha "$fname" || true)"
    if [ -z "$exp" ]; then
        err "No SHA256SUMS entry for $fname in $DATA_DIR/SHA256SUMS"
        return 1
    fi

    got="$(sha256_of "$fpath")"
    if [ "$got" != "$exp" ]; then
        err "$fname SHA256 mismatch! expected=$exp got=$got"
        return 1
    fi

    return 0
}

cmd_status() {
    kv=0
    [ "${1:-}" = "--kv" ] && kv=1
    need_root

    boot_dev="$(find_boot_dev)"
    cur_sha="$(sha256_of "$boot_dev")"
    and_sha="$(expected_sha boot_android.img || true)"
    lin_sha="$(expected_sha boot_linux.img || true)"

    cur_os="custom"
    if [ -n "$and_sha" ] && [ "$cur_sha" = "$and_sha" ]; then
        cur_os="android"
    elif [ -n "$lin_sha" ] && [ "$cur_sha" = "$lin_sha" ]; then
        cur_os="linux"
    fi

    lin_ok="missing"
    if [ -f "$DATA_DIR/boot_linux.img" ]; then
        if verify_image boot_linux.img >/dev/null 2>&1; then
            lin_ok="ok"
        else
            lin_ok="invalid"
        fi
    fi

    and_ok="missing"
    if [ -f "$DATA_DIR/boot_android.img" ]; then
        if verify_image boot_android.img >/dev/null 2>&1; then
            and_ok="ok"
        else
            and_ok="invalid"
        fi
    fi

    check_sdcard

    if [ "$kv" = "1" ]; then
        printf 'HOST_OS=android\n'
        printf 'BOOT_DEV=%s\n' "$boot_dev"
        printf 'BOOT_BYTES=%s\n' "$BOOT_PART_BYTES"
        printf 'CURRENT_BOOT=%s\n' "$cur_os"
        printf 'CURRENT_SHA256=%s\n' "$cur_sha"
        printf 'LINUX_IMG_STATUS=%s\n' "$lin_ok"
        printf 'LINUX_EXPECTED_SHA256=%s\n' "$lin_sha"
        printf 'ANDROID_IMG_STATUS=%s\n' "$and_ok"
        printf 'ANDROID_EXPECTED_SHA256=%s\n' "$and_sha"
        printf 'SD_HW=%s\n' "$SD_HW"
        printf 'SD_ROOTFS=%s\n' "$SD_ROOTFS"
        printf 'SD_ROOTFS_PATH=%s\n' "$SD_ROOTFS_PATH"
    else
        log "Host OS         : Android"
        log "Boot partition  : $boot_dev ($BOOT_PART_BYTES bytes)"
        log "Current boot    : $cur_os"
        log "Current SHA256  : $cur_sha"
        log "boot_linux.img  : $lin_ok"
        log "boot_android.img: $and_ok"
        log "SD card hw      : $SD_HW"
        log "SD alpine.ext4  : $SD_ROOTFS ${SD_ROOTFS_PATH:+($SD_ROOTFS_PATH)}"
    fi
}

cmd_verify() {
    need_root
    boot_dev="$(find_boot_dev)"
    log "Boot partition OK: $boot_dev ($BOOT_PART_BYTES bytes)"
    verify_image boot_linux.img && log "boot_linux.img: OK"
    if [ -f "$DATA_DIR/boot_android.img" ]; then
        verify_image boot_android.img && log "boot_android.img: OK"
    else
        log "boot_android.img: not present (optional on Android side; run backup-android to save)"
    fi
}

flash_target() {
    target_name="$1"
    no_reboot="$2"
    force="$3"

    need_root
    acquire_lock

    boot_dev="$(find_boot_dev)"
    log "Target partition verified: $boot_dev ($BOOT_PART_BYTES bytes)"

    if [ "$target_name" = "boot_linux.img" ]; then
        check_sdcard
        if [ "$SD_HW" != "present" ] && [ "$force" != "1" ]; then
            die "SD card (mmcblk0) not detected! Insert SD card or pass --force."
        fi
        if [ "$SD_ROOTFS" = "missing" ] && [ "$force" != "1" ]; then
            die "SD card is mounted but alpine.ext4 was not found! Refusing to switch (use --force to override)."
        fi
        log "SD card check: hw=$SD_HW rootfs=$SD_ROOTFS"
    fi

    log "Verifying $target_name before flashing..."
    verify_image "$target_name" || die "Pre-flash verification failed for $target_name"
    exp_sha="$(expected_sha "$target_name")"
    log "Pre-flash SHA256 OK: $exp_sha"

    cur_sha="$(sha256_of "$boot_dev")"
    if [ "$cur_sha" = "$exp_sha" ]; then
        log "Boot partition ALREADY matches $target_name (skipping redundant UFS write)."
    else
        log "Flashing $DATA_DIR/$target_name -> $boot_dev (32 MiB)..."
        dd if="$DATA_DIR/$target_name" of="$boot_dev" bs="$DD_BS" conv=fsync 2>&1 || die "dd write failed!"
        sync
        blockdev --flushbufs "$boot_dev" 2>/dev/null || true

        log "Reading back $boot_dev for SHA256 verification..."
        rb_sha="$(sha256_of "$boot_dev")"
        if [ "$rb_sha" != "$exp_sha" ]; then
            err "READBACK SHA256 MISMATCH! expected=$exp_sha got=$rb_sha"
            if [ "$target_name" != "boot_android.img" ] && verify_image boot_android.img >/dev/null 2>&1; then
                err "Attempting emergency rollback to boot_android.img (WILL NOT REBOOT)..."
                dd if="$DATA_DIR/boot_android.img" of="$boot_dev" bs="$DD_BS" conv=fsync 2>&1 || true
                sync
            fi
            die "Aborted reboot due to readback mismatch!"
        fi
        log "Readback SHA256 verified OK: $rb_sha"
    fi

    if [ "$no_reboot" = "1" ]; then
        log "Done (--no-reboot specified; system will boot $target_name on next reboot)."
        return 0
    fi

    log "REBOOTING gracefully into $target_name..."
    sync
    sleep 1
    svc power reboot 2>/dev/null || reboot
}

cmd_backup_android() {
    need_root
    acquire_lock

    boot_dev="$(find_boot_dev)"
    tmp="$DATA_DIR/boot_android.img.tmp"
    log "Dumping current $boot_dev -> $tmp ..."
    dd if="$boot_dev" of="$tmp" bs="$DD_BS" conv=fsync 2>&1 || die "dd read failed"
    sync

    sz="$(file_size "$tmp")"
    [ "$sz" -eq "$BOOT_PART_BYTES" ] || { rm -f "$tmp"; die "Unexpected dump size: $sz"; }
    check_magic "$tmp" || { rm -f "$tmp"; die "Current boot partition lacks ANDROID! magic"; }

    new_sha="$(sha256_of "$tmp")"
    lin_sha="$(expected_sha boot_linux.img || true)"
    if [ -n "$lin_sha" ] && [ "$new_sha" = "$lin_sha" ]; then
        rm -f "$tmp"
        die "Current boot partition is boot_linux.img! Refusing to overwrite boot_android.img with Linux boot."
    fi

    mv -f "$tmp" "$DATA_DIR/boot_android.img"
    chmod 0644 "$DATA_DIR/boot_android.img"

    sums="$DATA_DIR/SHA256SUMS"
    sums_tmp="$DATA_DIR/SHA256SUMS.tmp"
    if [ -f "$sums" ]; then
        grep -v '  boot_android\.img$' "$sums" > "$sums_tmp" 2>/dev/null || true
    else
        : > "$sums_tmp"
    fi
    printf '%s  boot_android.img\n' "$new_sha" >> "$sums_tmp"
    mv -f "$sums_tmp" "$sums"
    chmod 0644 "$sums"

    log "Saved boot_android.img (sha256=$new_sha)"
}

cmd_sync_from_sd() {
    need_root
    acquire_lock

    src_dir=""
    for d in /mnt/media_rw/*/boot-switch; do
        if [ -f "$d/SHA256SUMS" ]; then
            src_dir="$d"
            break
        fi
    done
    [ -n "$src_dir" ] || die "No /mnt/media_rw/*/boot-switch/SHA256SUMS found on SD card"

    log "Found SD boot-switch directory: $src_dir"
    (cd "$src_dir" && sha256sum -c SHA256SUMS) || die "SD card SHA256SUMS verification failed!"

    for f in boot_linux.img boot_android.img; do
        if [ -f "$src_dir/$f" ]; then
            log "Copying $f..."
            cp -f "$src_dir/$f" "$DATA_DIR/$f.tmp"
            mv -f "$DATA_DIR/$f.tmp" "$DATA_DIR/$f"
            chmod 0644 "$DATA_DIR/$f"
        fi
    done
    cp -f "$src_dir/SHA256SUMS" "$DATA_DIR/SHA256SUMS.tmp"
    mv -f "$DATA_DIR/SHA256SUMS.tmp" "$DATA_DIR/SHA256SUMS"
    chmod 0644 "$DATA_DIR/SHA256SUMS"
    sync

    verify_image boot_linux.img && log "Synced and verified boot_linux.img OK"
}

CMD="${1:-}"
[ $# -gt 0 ] && shift

NO_REBOOT=0
FORCE=0
KV=0
for arg in "$@"; do
    case "$arg" in
        --no-reboot) NO_REBOOT=1 ;;
        --force)     FORCE=1 ;;
        --kv)        KV=1 ;;
        *)           die "Unknown argument: $arg" ;;
    esac
done

case "$CMD" in
    status)
        if [ "$KV" = "1" ]; then cmd_status --kv; else cmd_status; fi
        ;;
    verify)
        cmd_verify
        ;;
    to-linux)
        flash_target boot_linux.img "$NO_REBOOT" "$FORCE"
        ;;
    to-android)
        flash_target boot_android.img "$NO_REBOOT" "$FORCE"
        ;;
    backup-android)
        cmd_backup_android
        ;;
    sync-from-sd)
        cmd_sync_from_sd
        ;;
    *)
        cat <<'EOF'
Usage: boot-switch.sh <command> [options]

Commands:
  status [--kv]               Show boot partition, image SHA256, and SD status
  verify                      Verify boot partition and stored boot images
  to-linux [--no-reboot]      Flash boot_linux.img (verified) and reboot to Debian
  to-android [--no-reboot]    Restore boot_android.img (verified) and reboot
  backup-android              Dump current Android boot partition & update SHA256SUMS
  sync-from-sd                Sync verified boot images from SD /boot-switch/
EOF
        exit 1
        ;;
esac
