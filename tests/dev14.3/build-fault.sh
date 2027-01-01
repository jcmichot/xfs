#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Build isolated fault-injection fixtures. Never install this xfs.ko.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private fault working directory}" "${D:?FreeBSD sysroots}"
version=$1
case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
cd "$ROOT"
sys=$D/vm$version
output=$(KERNEL_SRC="$D/src$version/usr/src/sys" SYSROOT="$sys" \
    VNODE_HEADERS="$D/obj$version" bash tests/legacy/cross-build.sh "$version" fault)
ln -sfn "$output/xfs.ko" "$WORK/xfs.ko"
for pair in 'tests/dev14.1/links.c links_test links-linux' \
            'tests/dev14/rename.c rename_test rename-linux'; do
    read -r source binary linux_binary <<< "$pair"
    cc -O2 -Wall -Wextra -Werror -static "$source" -o "$WORK/$linux_binary"
    clang-19 -target x86_64-unknown-freebsd$version --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source" -o "$WORK/$binary.o"
    ld.lld-19 -o "$WORK/$binary" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$WORK/$binary.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
printf '%s\n' "$output"
