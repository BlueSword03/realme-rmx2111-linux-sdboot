#!/bin/bash
# build-mesa-zink.sh — 在 RMX2111 真机上构建隔离前缀的 Mesa Zink（/opt/mesa-zink）
#
# 为什么要这个脚本：Debian 12 bookworm 自带 Mesa 22.3.6 的 zink 在
# EGL Wayland window surface 上 eglMakeCurrent 时会解引用空指针 SIGSEGV
# （见 gpu/README.md 5.1 节）。bookworm-backports 已提供 25.0.7（推荐，见
# gpu/mesa/README.md 的路线 A）；本脚本是不想动系统包时的隔离前缀路线 B：
#   源码树解包在 /tmp（tmpfs），ninja install 到 /opt/mesa-zink，
#   不改 /usr/lib/aarch64-linux-gnu 下任何系统 Mesa，随时可删目录回退。
#
# 用法（手机端以 root 执行）：
#   sh build-mesa-zink.sh            # 默认 Mesa 24.3.4 + zink/softpipe
#   MESA_VER=24.2.8 sh build-mesa-zink.sh
#   PREFIX=/opt/mesa-zink JOBS=8 sh build-mesa-zink.sh
#
# 依赖（bookworm 原生 apt 即可，全部是 build-only，不替换系统运行时）：
#   apt-get install -y --no-install-recommends \
#     build-essential python3-venv python3-pip bison flex pkg-config \
#     libdrm-dev libwayland-dev libwayland-egl-backend-dev wayland-protocols \
#     libx11-dev libxext-dev libxrandr-dev libxxf86vm-dev \
#     libxcb1-dev libxcb-dri3-dev libxcb-present-dev libxcb-shm0-dev \
#     libxcb-randr0-dev libxcb-glx0-dev libxcb-xfixes0-dev \
#     libxshmfence-dev libzstd-dev libexpat1-dev libelf-dev
#   （meson >= 1.1 由 venv 里的 pip 装，bookworm 系统 meson 只有 1.0.1，不够）
set -eo pipefail

MESA_VER=${MESA_VER:-24.3.4}
PREFIX=${PREFIX:-/opt/mesa-zink}
JOBS=${JOBS:-$(nproc)}
SRC_URL=${SRC_URL:-https://archive.mesa3d.org/mesa-${MESA_VER}.tar.xz}
WORK=${WORK:-/tmp/mesa-src}
BUILD=${BUILD:-/tmp/mesa-build}
VENV=${VENV:-/tmp/mesonvenv}

say() { printf '\n\033[1;34m==> %s\033[0m\n' "$*"; }

say "0. 空间与工具链自检"
df -h / /tmp
[ "$(df -Pm /tmp | awk 'NR==2{print $4}')" -ge 2500 ] || {
  echo "ERR: /tmp 可用空间 < 2.5 GiB，Mesa 源码 + 构建目录约需 2 GiB" >&2; exit 1; }
command -v gcc ninja pkg-config >/dev/null

say "1. 准备 meson（bookworm 系统 1.0.1 太旧，Mesa 24.3 要求 >= 1.1）"
if [ ! -x "$VENV/bin/meson" ]; then
  python3 -m venv "$VENV"
  "$VENV/bin/pip" install -q --upgrade pip meson mako pyyaml
fi
"$VENV/bin/meson" --version

say "2. 下载并解包 Mesa ${MESA_VER}（${SRC_URL}）"
mkdir -p "$WORK" && cd "$WORK"
if [ ! -f "mesa-${MESA_VER}.tar.xz" ]; then
  curl -fL --retry 3 --max-time 600 -o "mesa-${MESA_VER}.tar.xz" "$SRC_URL"
fi
xz -t "mesa-${MESA_VER}.tar.xz"      # 必须校验：这个站点偶发截断下载
rm -rf "mesa-${MESA_VER}" && tar xf "mesa-${MESA_VER}.tar.xz"

say "3. meson setup（精简参数：只用 zink，无 LLVM / 无 Vulkan / 无 X11 GLX）"
cd "mesa-${MESA_VER}"
rm -rf "$BUILD"
"$VENV/bin/meson" setup "$BUILD" \
  --prefix="$PREFIX" --libdir=lib \
  -Dbuildtype=release \
  -Dgallium-drivers=zink,softpipe \
  -Dvulkan-drivers= \
  -Dplatforms=wayland \
  -Dgbm=enabled -Degl=enabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true \
  -Dglx=disabled \
  -Dllvm=disabled \
  -Dvideo-codecs= \
  -Dvalgrind=disabled -Dlibunwind=disabled \
  -Db_lto=false

say "4. ninja -j${JOBS}（8 核约 12–18 分钟）"
ninja -C "$BUILD" -j"$JOBS"

say "5. ninja install -> ${PREFIX}"
ninja -C "$BUILD" install

say "6. 补齐 DRI 驱动符号链接"
# Mesa 24.3 把 *_dri.so 改成 libdril_dri.so 的软链，但 targets/dril 只在
# with_glx=='dri' 或 platforms 含 x11/xcb 时才进构建。我们用的是
# -Dplatforms=wayland -Dglx=disabled，所以 ninja install 只装
# libgallium-<ver>.so，不会建 lib/dri/。这里手动补齐。
GALLIUM=$(ls "$PREFIX"/lib/libgallium-*.so 2>/dev/null | head -1)
if [ -z "$GALLIUM" ]; then
  echo "ERR: 没找到 $PREFIX/lib/libgallium-*.so" >&2; exit 1
fi
mkdir -p "$PREFIX/lib/dri" && cd "$PREFIX/lib/dri"
for d in zink swrast softpipe kms_swrast; do
  ln -sf "../$(basename "$GALLIUM")" "${d}_dri.so"
done
echo "  libgallium = $(basename "$GALLIUM")"

say "7. 产物自检"
for f in lib/libEGL_mesa.so.0 lib/libgbm.so.1 lib/libglapi.so.0 \
         lib/libgallium-*.so lib/dri/zink_dri.so lib/dri/softpipe_dri.so \
         share/glvnd/egl_vendor.d/50_mesa.json; do
  if ls "$PREFIX"/$f >/dev/null 2>&1; then echo "  OK   $PREFIX/$f"; else echo "  MISS $PREFIX/$f" >&2; fi
done

say "8. 清理构建目录（源码树保留可复用；要彻底删就 rm -rf $WORK）"
du -sh "$BUILD"
rm -rf "$BUILD"
df -h / /tmp
echo
echo "完成。启用方式："
echo "  . /usr/local/share/rmx-gpu/zink-env.sh          # 默认走系统 Mesa（backports 25.x）"
echo "  RMX_MESA_PREFIX=$PREFIX . /usr/local/share/rmx-gpu/zink-env.sh   # 改用隔离前缀"
