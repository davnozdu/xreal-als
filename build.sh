#!/bin/sh
set -eu
mkdir -p dist
zig cc -target aarch64-linux-gnu.2.17 -std=gnu17 -O2 -Wall -Wextra -Werror \
    -mcpu=cortex_a53 \
    -Wl,--disable-new-dtags,-rpath,/usrdata/pilot/bin:/lib:/usr/lib \
    src/xreal_als.c -ldl -lm -o dist/xreal_als
ls -lh dist/xreal_als
