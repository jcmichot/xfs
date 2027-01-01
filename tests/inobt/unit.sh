#!/bin/sh
# Debian 13 userland test. No devices or images.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -f "$work/split"; rmdir "$work"' EXIT
cc -std=c17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
   -no-pie "$here/split.c" -o "$work/split"
# LeakSanitizer cannot attach in a traced sandbox.
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 "$work/split"
