#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Build ONLY disposable diagnostic modules from a private copy. Never
# install them. The production tree and binaries do not receive the patch.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private build directory}" "${D:?FreeBSD sysroots}"
tree=$(mktemp -d "$WORK/retirement-fault-source.XXXX")
mkdir -p "$tree/tests"
cp -a "$ROOT/src" "$tree/"
for directory in legacy large fragmented dir2; do
    cp -a "$ROOT/tests/$directory" "$tree/tests/"
done
(cd "$tree" && patch -p1 < "$ROOT/tests/dev14.9/retirement-fault.patch")
source_file=$ROOT/tests/dev14.9/retirement-fault.c
cc -Wall -Wextra -Werror -O2 -static "$source_file" -o "$WORK/retirement-fault-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version; target=$WORK/retirement-fault-$version
    mkdir "$target"
    output=$(cd "$tree" && KERNEL_SRC="$D/src$version/usr/src/sys" SYSROOT="$sys" \
        VNODE_HEADERS="$D/obj$version" bash tests/legacy/cross-build.sh "$version" fault)
    ln -s "$output/xfs.ko" "$target/xfs.ko"
    clang-19 -target x86_64-unknown-freebsd$version --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source_file" -o "$target/retirement-fault.o"
    ld.lld-19 -o "$target/retirement-fault" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$target/retirement-fault.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
    sha256sum "$target/xfs.ko"
done
