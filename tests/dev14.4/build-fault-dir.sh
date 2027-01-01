#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Diagnostic module only; never install it.
set -euo pipefail
: "${ROOT:?}" "${WORK:?empty dedicated fault workdir}" "${D:?}"
version=$1
case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
cd "$ROOT"
sys=$D/vm$version
output=$(KERNEL_SRC="$D/src$version/usr/src/sys" SYSROOT="$sys" \
    VNODE_HEADERS="$D/obj$version" bash tests/legacy/cross-build.sh "$version" fault)
ln -s "$output/xfs.ko" "$WORK/xfs.ko"
cc -O2 -Wall -Wextra -Werror -static tests/dev14.4/fault-dir.c -o "$WORK/fault-dir-linux"
clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
    -Wall -Wextra -Werror -O2 -c tests/dev14.4/fault-dir.c -o "$WORK/fault-dir.o"
ld.lld-19 -o "$WORK/fault-dir" --dynamic-linker /libexec/ld-elf.so.1 \
    "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$WORK/fault-dir.o" \
    "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
