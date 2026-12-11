#!/usr/bin/env bash
# ============================================================================
# Deploy RMX2111 Boot-Switch to Android 13 (via adb + Magisk su)
#
# Installs:
#   - /data/local/boot-switch/boot-switch.sh
#   - /data/local/boot-switch/boot_linux.img   (32 MiB zero-padded)
#   - /data/local/boot-switch/boot_android.img (32 MiB)
#   - /data/local/boot-switch/SHA256SUMS
#   - dev.rmx2111.bootswitch APK (Main UI + Quick Settings Tile)
# ============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ -d "$SCRIPT_DIR/images" && -f "$SCRIPT_DIR/images/SHA256SUMS" ]]; then
    IMG_DIR="$SCRIPT_DIR/images"
else
    IMG_DIR="$SCRIPT_DIR/build/images"
fi
if [[ -f "$SCRIPT_DIR/android/BootSwitch-rmx2111.apk" ]]; then
    APK="$SCRIPT_DIR/android/BootSwitch-rmx2111.apk"
else
    APK="$SCRIPT_DIR/build/BootSwitch-rmx2111.apk"
fi
SCRIPT_SRC="$SCRIPT_DIR/android/boot-switch.sh"

say() { printf '\033[1;34m==> %s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }
die() { printf '  \033[31m✗ %s\033[0m\n' "$*" >&2; exit 1; }

if [[ ! -f "$IMG_DIR/SHA256SUMS" ]]; then
    [[ -f "$SCRIPT_DIR/prepare-images.sh" ]] || die "Missing images/SHA256SUMS"
    say "Prepared images missing, running prepare-images.sh..."
    bash "$SCRIPT_DIR/prepare-images.sh"
fi

if [[ ! -f "$APK" ]]; then
    [[ -f "$SCRIPT_DIR/android/build-apk.sh" ]] || die "Missing BootSwitch-rmx2111.apk"
    say "APK missing, running android/build-apk.sh (Gradle, 首次需联网拉依赖)..."
    if ! bash "$SCRIPT_DIR/android/build-apk.sh"; then
        cat >&2 <<'BUILDHELP'
  ✗ APK 构建失败。可任选其一：
    1) 在有 Gradle（>= 9.3）+ JDK 11+ + Android SDK 的机器上执行
       bash android/build-apk.sh
    2) 直接使用发布包 rmx2111-boot-switch-v*.tar.gz 里已编译好的
       android/BootSwitch-rmx2111.apk
BUILDHELP
        exit 1
    fi
fi

say "Checking adb & Magisk root"
adb devices | awk 'NR>1 && $2=="device" {found=1} END{exit !found}' \
    || die "No online Android device via adb (boot into Android and enable USB debugging)"
adb shell "su -c 'id -u'" | tr -d '\r\n' | grep -qx '0' \
    || die "Magisk root (su) failed via adb shell"
ok "Android adb + root ready"

say "Staging files to /data/local/tmp/bs-stage"
adb shell "rm -rf /data/local/tmp/bs-stage && mkdir -p /data/local/tmp/bs-stage"
adb push "$SCRIPT_SRC"               /data/local/tmp/bs-stage/boot-switch.sh
adb push "$IMG_DIR/boot_linux.img"   /data/local/tmp/bs-stage/boot_linux.img
adb push "$IMG_DIR/boot_android.img" /data/local/tmp/bs-stage/boot_android.img
adb push "$IMG_DIR/SHA256SUMS"       /data/local/tmp/bs-stage/SHA256SUMS

say "Installing into /data/local/boot-switch (root:root)"
adb shell "su -c '
set -e
mkdir -p /data/local/boot-switch
mv -f /data/local/tmp/bs-stage/boot-switch.sh   /data/local/boot-switch/boot-switch.sh
mv -f /data/local/tmp/bs-stage/boot_linux.img   /data/local/boot-switch/boot_linux.img
mv -f /data/local/tmp/bs-stage/boot_android.img /data/local/boot-switch/boot_android.img
mv -f /data/local/tmp/bs-stage/SHA256SUMS       /data/local/boot-switch/SHA256SUMS
rmdir /data/local/tmp/bs-stage 2>/dev/null || rm -rf /data/local/tmp/bs-stage
chown 0:0 /data/local/boot-switch /data/local/boot-switch/*
chmod 0755 /data/local/boot-switch /data/local/boot-switch/boot-switch.sh
chmod 0644 /data/local/boot-switch/boot_linux.img /data/local/boot-switch/boot_android.img /data/local/boot-switch/SHA256SUMS
sync
'"
ok "Scripts & 32 MiB images installed"

say "Installing BootSwitch APK"
adb install -r "$APK"
ok "APK installed (remember to grant Magisk Root on first launch, and add the Quick Settings Tile!)"

say "Running on-device status & SHA256 verification"
adb shell "su -c '/system/bin/sh /data/local/boot-switch/boot-switch.sh status && /system/bin/sh /data/local/boot-switch/boot-switch.sh verify'"
ok "Android side deployment complete!"
