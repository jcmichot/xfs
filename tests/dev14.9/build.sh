#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private build directory}" "${D:?FreeBSD sysroots}"
source_file=$ROOT/tests/dev14.9/orphan.c
cc -Wall -Wextra -Werror -O2 -static "$source_file" -o "$WORK/orphan-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version; target=$WORK/window-$version
    clang-19 -target x86_64-unknown-freebsd$version --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source_file" -o "$target/orphan.o"
    ld.lld-19 -o "$target/orphan" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$target/orphan.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
