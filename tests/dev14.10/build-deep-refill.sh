#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}"
cd "$ROOT"
source=tests/dev14.10/deep-refill.c
cc -O2 -Wall -Wextra -Werror -static "$source" -o "$WORK/deep-refill-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source" -o "$build/deep-refill.o"
    ld.lld-19 -o "$build/deep-refill" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/deep-refill.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
