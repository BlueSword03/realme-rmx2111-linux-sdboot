#!/bin/sh
# Build the Phase 1 test programs in-tree.  Run on the phone (or any aarch64
# Debian 12 with libvulkan-dev / libegl1-mesa-dev / libgles2-mesa-dev).
set -e
cd "$(dirname "$0")"
gcc -O2 -Wall -o ion_test ion_test.c
gcc -O2 -Wall -o ion_vk ion_vk_roundtrip.c -lvulkan
wayland-scanner client-header \
  /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml /tmp/xdg-shell-client-protocol.h
wayland-scanner private-code \
  /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml /tmp/xdg-shell-protocol.c
gcc -O2 -Wall -o gpu_3d_onscreen gpu_3d_onscreen.c /tmp/xdg-shell-protocol.c \
    -I/tmp -lwayland-client -lEGL -lGLESv2 -lm
echo "built: ion_test ion_vk gpu_3d_onscreen"
