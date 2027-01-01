#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private build directory}" "${D:?FreeBSD sysroots}"
source_file=$ROOT/tests/dev14.9/rsync-open.c
cc -Wall -Wextra -Werror -O2 -static "$source_file" -o "$WORK/rsync-open-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version; target=$WORK/window-$version
    clang-19 -target x86_64-unknown-freebsd$version --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source_file" -o "$target/rsync-open.o"
    ld.lld-19 -o "$target/rsync-open" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$target/rsync-open.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
