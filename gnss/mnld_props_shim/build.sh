#!/bin/sh
set -eu
DIR=$(cd "$(dirname "$0")" && pwd)
CC="${CC:-aarch64-linux-gnu-gcc}"
"$CC" -shared -fPIC -O2 -nostdlib -Wall -Wextra \
    -Wl,-soname,librmx_mnld_props.so \
    -o "$DIR/librmx_mnld_props.so" \
    "$DIR/rmx_mnld_props.c"
ls -la "$DIR/librmx_mnld_props.so"
