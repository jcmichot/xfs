#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private workspace}" "${D:?sysroots}"
cd "$ROOT"
source=tests/dev14.10/deep.c
cc -O2 -Wall -Wextra -Werror -static "$source" -o "$WORK/deep-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    mkdir -p "$build"
    clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source" -o "$build/deep.o"
    ld.lld-19 -o "$build/deep" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/deep.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
        -DTARGET_FILE='"/all-targets"' -Wall -Wextra -Werror -O2 -c "$source" -o "$build/deep-verify.o"
    ld.lld-19 -o "$build/deep-verify" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/deep-verify.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
