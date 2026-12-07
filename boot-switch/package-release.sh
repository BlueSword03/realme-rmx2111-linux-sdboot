#!/usr/bin/env bash
# ============================================================================
# Package self-contained RMX2111 Boot-Switch release archive
#
# Output:
#   build/rmx2111-boot-switch-<VERSION>.tar.gz
#   build/rmx2111-boot-switch-<VERSION>.tar.gz.sha256
#
# Extracting the archive allows running `bash deploy-android.sh` and
# `bash deploy-linux.sh --ssh root@192.168.42.2` directly with zero build tools.
# ============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VERSION="${1:-v1.0}"
BUILD_DIR="$SCRIPT_DIR/build"
PKG_NAME="rmx2111-boot-switch-${VERSION}"
STAGE_DIR="$BUILD_DIR/${PKG_NAME}"
OUT_TAR="$BUILD_DIR/${PKG_NAME}.tar.gz"

say() { printf '\033[1;34m==> %s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }

say "1. Building fresh 32 MiB boot images"
bash "$SCRIPT_DIR/prepare-images.sh"

say "2. Building & signing Android APK"
bash "$SCRIPT_DIR/android/build-apk.sh"

say "3. Building Linux offline bundle"
bash "$SCRIPT_DIR/deploy-linux.sh" --bundle

say "4. Assembling standalone release archive: $PKG_NAME"
rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR/android" "$STAGE_DIR/linux" "$STAGE_DIR/images"

cp "$SCRIPT_DIR/README.md"                              "$STAGE_DIR/README.md"
cp "$SCRIPT_DIR/deploy-android.sh"                      "$STAGE_DIR/deploy-android.sh"
cp "$SCRIPT_DIR/deploy-linux.sh"                        "$STAGE_DIR/deploy-linux.sh"
cp "$SCRIPT_DIR/android/boot-switch.sh"                 "$STAGE_DIR/android/boot-switch.sh"
cp "$BUILD_DIR/BootSwitch-rmx2111.apk"                  "$STAGE_DIR/android/BootSwitch-rmx2111.apk"
cp "$SCRIPT_DIR/linux/boot-switch"                      "$STAGE_DIR/linux/boot-switch"
cp "$SCRIPT_DIR/linux/switch-to-android-gui.py"         "$STAGE_DIR/linux/switch-to-android-gui.py"
cp "$SCRIPT_DIR/linux/switch-to-android.desktop"        "$STAGE_DIR/linux/switch-to-android.desktop"
cp "$SCRIPT_DIR/linux/switch-to-android.svg"            "$STAGE_DIR/linux/switch-to-android.svg"
cp "$SCRIPT_DIR/linux/90-boot-switch"                   "$STAGE_DIR/linux/90-boot-switch"
cp "$BUILD_DIR/images/boot_android.img"                 "$STAGE_DIR/images/boot_android.img"
cp "$BUILD_DIR/images/boot_linux.img"                   "$STAGE_DIR/images/boot_linux.img"
cp "$BUILD_DIR/images/SHA256SUMS"                       "$STAGE_DIR/images/SHA256SUMS"
cp "$BUILD_DIR/images/boot-meta.env"                    "$STAGE_DIR/images/boot-meta.env"

chmod 0755 "$STAGE_DIR/deploy-android.sh" "$STAGE_DIR/deploy-linux.sh" \
           "$STAGE_DIR/android/boot-switch.sh" "$STAGE_DIR/linux/boot-switch" \
           "$STAGE_DIR/linux/switch-to-android-gui.py"

(
    cd "$STAGE_DIR"
    sha256sum \
        README.md \
        deploy-android.sh \
        deploy-linux.sh \
        android/boot-switch.sh \
        android/BootSwitch-rmx2111.apk \
        linux/boot-switch \
        linux/switch-to-android-gui.py \
        linux/switch-to-android.desktop \
        linux/switch-to-android.svg \
        linux/90-boot-switch \
        images/boot_android.img \
        images/boot_linux.img \
        images/SHA256SUMS \
        images/boot-meta.env > RELEASE_SHA256SUMS
    sha256sum -c RELEASE_SHA256SUMS >/dev/null
)

tar -C "$BUILD_DIR" -czf "$OUT_TAR" "$PKG_NAME"
(
    cd "$BUILD_DIR"
    sha256sum "$(basename "$OUT_TAR")" > "$(basename "$OUT_TAR").sha256"
    sha256sum -c "$(basename "$OUT_TAR").sha256"
)

rm -rf "$STAGE_DIR"
ok "Release archive ready: $OUT_TAR ($(stat -c%s "$OUT_TAR") bytes)"
