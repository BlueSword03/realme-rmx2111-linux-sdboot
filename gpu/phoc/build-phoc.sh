#!/bin/bash
# build-phoc.sh — build the patched phoc 0.24.0 (Mali-G57 / zink fix) on the
# RMX2111 device (or any Debian 12 aarch64 host) WITHOUT touching the runtime
# libraries.
#
# Why this script exists: on this image `libwlroots-dev` cannot be installed
# through apt because `libelogind0` conflicts with `libsystemd0` and
# backports' `libgbm1` is newer than bookworm's `libgbm-dev`.  Instead we
# download the needed `*-dev` .debs and unpack them into a private prefix,
# then point pkg-config at it.  The resulting `phoc` binary still links the
# *system* shared libraries at runtime.
#
# Usage:
#   ./build-phoc.sh              # build only (leaves build/src/phoc)
#   ./build-phoc.sh --install    # build and install to /usr/bin/phoc
#
# Requires: root (or sudo), network access to the Debian mirror.
set -eu

PREFIX=/opt/phoc-deps
DEBS=/opt/phoc-debs
SRCDIR=/opt/phoc-src
PHOC_VER=v0.24.0
INSTALL=0
[ "${1:-}" = "--install" ] && INSTALL=1

HERE=$(cd "$(dirname "$0")" && pwd)
PATCH="$HERE/../patches/0003-phoc-linear-modifier-thumbnail.patch"

[ -r "$PATCH" ] || { echo "patch not found: $PATCH" >&2; exit 1; }

mkdir -p "$DEBS" "$SRCDIR" "$PREFIX"

# --- 1. fetch and extract the build dependencies -------------------------
# Transitive closure of gtk+-3.0 + gnome-desktop-3.0 + wlroots.
PKGS="meson ninja-build pkg-config gcc \
  libwlroots-dev libgbm-dev libgtk-3-dev libglib2.0-dev libglib2.0-dev-bin \
  libgnome-desktop-3-dev libhandy-1-dev libgirepository1.0-dev \
  libinput-dev libdrm-dev libpixman-1-dev libwayland-dev libxkbcommon-dev \
  libxcb1-dev libxcb-composite0-dev libxcb-dri3-dev libxcb-icccm4-dev \
  libxcb-image0-dev libxcb-present-dev libxcb-render0-dev \
  libxcb-render-util0-dev libxcb-res0-dev libxcb-xfixes0-dev \
  libxcb-xinput-dev libx11-xcb-dev libcap-dev libseat-dev libsystemd-dev \
  libudev-dev libblkid-dev libmount-dev libselinux1-dev libsepol-dev \
  libpcre2-dev libffi-dev zlib1g-dev \
  libharfbuzz-dev libfreetype-dev libfontconfig-dev libfontconfig1-dev \
  libpng-dev libjpeg62-turbo-dev libtiff-dev libwebp-dev libdeflate-dev \
  liblzma-dev libbrotli-dev libexpat1-dev libcairo2-dev libpango1.0-dev \
  libgdk-pixbuf-2.0-dev libatk1.0-dev libepoxy-dev libxml2-dev \
  libfribidi-dev libgraphite2-dev libdatrie-dev libthai-dev \
  libxft-dev libxrender-dev libxext-dev libxi-dev libxtst-dev \
  libxrandr-dev libxcursor-dev libxfixes-dev libxcomposite-dev \
  libxdamage-dev libxinerama-dev libatk-bridge2.0-dev libdbus-1-dev \
  gsettings-desktop-schemas-dev libseccomp-dev libxkbregistry-dev"

echo "== fetching $PKGS"
for p in $PKGS; do
    ( cd "$DEBS" && apt-get download "$p" >/dev/null 2>&1 ) || true
done
for d in "$DEBS"/*.deb; do dpkg-deb -x "$d" "$PREFIX" 2>/dev/null || true; done
# Static archives from the -dev debs shadow the shared libraries at link time.
rm -f "$PREFIX"/usr/lib/*/lib*.a

# Headers / data that live outside the -dev packages.
for d in wayland-protocols gsettings-desktop-schemas xkeyboard-config iso-codes; do
    [ -e "$PREFIX/usr/share/$d" ] || ln -sfn "/usr/share/$d" "$PREFIX/usr/share/$d" 2>/dev/null || true
done
for e in /usr/include/*; do
    b=$(basename "$e"); [ -e "$PREFIX/usr/include/$b" ] || ln -sfn "$e" "$PREFIX/usr/include/$b"
done
for e in /usr/lib/*/lib*.so*; do
    b=$(basename "$e"); [ -e "$PREFIX/usr/lib/$(basename "$(dirname "$e")")/$b" ] || \
        ln -sfn "$e" "$PREFIX/usr/lib/$(basename "$(dirname "$e")")/$b" 2>/dev/null || true
done

# --- 2. download + patch phoc -------------------------------------------
echo "== fetching phoc $PHOC_VER"
cd "$SRCDIR"
if [ ! -d "phoc-$PHOC_VER" ]; then
    curl -L -o phoc.tar.gz \
        "https://gitlab.gnome.org/World/Phosh/phoc/-/archive/$PHOC_VER/phoc-$PHOC_VER.tar.gz"
    tar xzf phoc.tar.gz
fi
rm -rf "phoc-build-$PHOC_VER"
cp -r "phoc-$PHOC_VER" "phoc-build-$PHOC_VER"
cd "phoc-build-$PHOC_VER"
patch -p1 < "$PATCH"

# --- 3. build ------------------------------------------------------------
export PATH="$PREFIX/usr/bin:$PATH"
export PKG_CONFIG_PATH="$PREFIX/usr/lib/$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || echo aarch64-linux-gnu)/pkgconfig:$PREFIX/usr/share/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR="$PREFIX"

echo "== configuring"
rm -rf build
meson setup build --buildtype=debugoptimized \
    -Dtests=false -Dgtk_doc=false -Dxwayland=enabled -Dembed-wlroots=disabled
echo "== building"
ninja -C build -j"$(nproc)"

echo "== done: $(pwd)/build/src/phoc"
ls -l build/src/phoc

if [ "$INSTALL" = "1" ]; then
    echo "== installing to /usr/bin/phoc"
    [ -e /usr/bin/phoc.stock ] || cp -a /usr/bin/phoc /usr/bin/phoc.stock
    install -m 0755 build/src/phoc /usr/bin/phoc
    /usr/bin/phoc --version
fi
