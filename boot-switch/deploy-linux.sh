#!/usr/bin/env bash
# ============================================================================
# Deploy RMX2111 Boot-Switch to Debian 12 (Phosh)
#
# Modes:
#   bash deploy-linux.sh --bundle                 # Build offline tarball in build/
#   bash deploy-linux.sh --ssh [root@192.168.42.2]# Deploy live via SSH & verify
# ============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ -d "$SCRIPT_DIR/images" && -f "$SCRIPT_DIR/images/SHA256SUMS" ]]; then
    IMG_DIR="$SCRIPT_DIR/images"
else
    IMG_DIR="$SCRIPT_DIR/build/images"
fi
LINUX_DIR="$SCRIPT_DIR/linux"
BUNDLE="$SCRIPT_DIR/build/linux-boot-switch-bundle.tar.gz"

say() { printf '\033[1;34m==> %s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }
die() { printf '  \033[31m✗ %s\033[0m\n' "$*" >&2; exit 1; }

ensure_images() {
    if [[ ! -f "$IMG_DIR/SHA256SUMS" ]]; then
        say "Prepared images missing, running prepare-images.sh..."
        bash "$SCRIPT_DIR/prepare-images.sh"
    fi
}

build_bundle() {
    ensure_images
    local stage="$SCRIPT_DIR/build/linux-bundle-stage"
    rm -rf "$stage"
    mkdir -p "$stage/images"

    cp "$LINUX_DIR/boot-switch"               "$stage/boot-switch"
    cp "$LINUX_DIR/switch-to-android-gui.py"  "$stage/switch-to-android-gui"
    cp "$LINUX_DIR/switch-to-android.desktop" "$stage/switch-to-android.desktop"
    cp "$LINUX_DIR/switch-to-android.svg"     "$stage/switch-to-android.svg"
    cp "$LINUX_DIR/90-boot-switch"            "$stage/90-boot-switch"
    cp "$IMG_DIR/boot_android.img"            "$stage/images/boot_android.img"
    cp "$IMG_DIR/boot_linux.img"              "$stage/images/boot_linux.img"
    cp "$IMG_DIR/SHA256SUMS"                  "$stage/images/SHA256SUMS"

    cat > "$stage/install.sh" <<'EOF'
#!/bin/sh
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
[ "$(id -u)" = "0" ] || { echo "Please run as root"; exit 1; }

mkdir -p /opt/boot-switch \
         /usr/local/sbin \
         /usr/local/bin \
         /usr/share/applications \
         /usr/share/icons/hicolor/scalable/apps \
         /etc/sudoers.d

cp -f "$HERE/boot-switch"               /usr/local/sbin/boot-switch
cp -f "$HERE/switch-to-android-gui"     /usr/local/bin/switch-to-android-gui
cp -f "$HERE/switch-to-android.desktop" /usr/share/applications/switch-to-android.desktop
cp -f "$HERE/switch-to-android.svg"     /usr/share/icons/hicolor/scalable/apps/switch-to-android.svg
cp -f "$HERE/90-boot-switch"            /etc/sudoers.d/90-boot-switch

cp -f "$HERE/images/boot_android.img"   /opt/boot-switch/boot_android.img
cp -f "$HERE/images/boot_linux.img"     /opt/boot-switch/boot_linux.img
cp -f "$HERE/images/SHA256SUMS"         /opt/boot-switch/SHA256SUMS

chown root:root /usr/local/sbin/boot-switch \
                /usr/local/bin/switch-to-android-gui \
                /usr/share/applications/switch-to-android.desktop \
                /usr/share/icons/hicolor/scalable/apps/switch-to-android.svg \
                /etc/sudoers.d/90-boot-switch \
                /opt/boot-switch /opt/boot-switch/*

chmod 0755 /usr/local/sbin/boot-switch /usr/local/bin/switch-to-android-gui /opt/boot-switch
chmod 0644 /usr/share/applications/switch-to-android.desktop \
           /usr/share/icons/hicolor/scalable/apps/switch-to-android.svg \
           /opt/boot-switch/boot_android.img \
           /opt/boot-switch/boot_linux.img \
           /opt/boot-switch/SHA256SUMS
chmod 0440 /etc/sudoers.d/90-boot-switch

if command -v visudo >/dev/null 2>&1; then
    visudo -cf /etc/sudoers.d/90-boot-switch
fi
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database /usr/share/applications 2>/dev/null || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -f /usr/share/icons/hicolor 2>/dev/null || true
fi

sync
echo "[install] Running boot-switch status & verify..."
/usr/local/sbin/boot-switch status
/usr/local/sbin/boot-switch verify
echo "[install] Done! Look for '切换到 Android' in Phosh app drawer."
EOF
    chmod 0755 "$stage/install.sh" "$stage/boot-switch" "$stage/switch-to-android-gui"

    say "Packing offline bundle -> $BUNDLE"
    tar -C "$stage" -czf "$BUNDLE" .
    ok "Bundle created: $BUNDLE ($(stat -c%s "$BUNDLE") bytes)"
}

deploy_ssh() {
    local target="${1:-root@192.168.42.2}"
    local bundle_path="$BUNDLE"
    if [[ -f "$SCRIPT_DIR/linux-boot-switch-bundle.tar.gz" ]]; then
        bundle_path="$SCRIPT_DIR/linux-boot-switch-bundle.tar.gz"
        ok "Using pre-built release bundle: $bundle_path"
    else
        build_bundle
    fi
    say "Uploading bundle to $target:/tmp/linux-boot-switch-bundle.tar.gz"
    scp "$bundle_path" "$target:/tmp/linux-boot-switch-bundle.tar.gz"
    say "Extracting & installing on $target"
    ssh "$target" '
set -eu
rm -rf /tmp/bs-install && mkdir -p /tmp/bs-install
tar -xzf /tmp/linux-boot-switch-bundle.tar.gz -C /tmp/bs-install
sh /tmp/bs-install/install.sh
rm -rf /tmp/bs-install /tmp/linux-boot-switch-bundle.tar.gz
'
    ok "Linux side deployment complete on $target!"
}

MODE="${1:-}"
case "$MODE" in
    --bundle)
        build_bundle
        ;;
    --ssh)
        deploy_ssh "${2:-root@192.168.42.2}"
        ;;
    *)
        cat <<'EOF'
Usage:
  bash deploy-linux.sh --bundle                   Build offline linux-boot-switch-bundle.tar.gz
  bash deploy-linux.sh --ssh [root@192.168.42.2]  Deploy directly to running Debian Phosh via SSH
EOF
        exit 1
        ;;
esac
