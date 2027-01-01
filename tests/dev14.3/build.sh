#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Compile the actual module and the test programs with matching sysroots.
# See tests/v4trim/lab/env.example for the toolchain environment.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private working directory}" "${D:?FreeBSD sysroots}"
cd "$ROOT"
cc -O2 -Wall -Wextra -Werror -static tests/dev14.3/namespace.c -o "$WORK/namespace-linux"
cc -O2 -Wall -Wextra -Werror -static tests/dev14/rename.c -o "$WORK/rename-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    output=$(KERNEL_SRC="$D/src$version/usr/src/sys" SYSROOT="$sys" \
        VNODE_HEADERS="$D/obj$version" bash tests/legacy/cross-build.sh "$version")
    target=$WORK/window-$version
    mkdir -p "$target"
    for binary in xfs.ko newfs_xfs; do
        ln -sfn "$output/$binary" "$target/$binary"
    done
    ln -sfn "$output/exercise" "$target/large-exercise"
    for pair in 'tests/dev14.3/namespace.c namespace' 'tests/dev14/rename.c rename_test' \
        'tests/dev14.2/directories.c directories' 'tests/dev14.2/v5-read.c v5-read'; do
        read -r source binary <<< "$pair"
        clang-19 -target x86_64-unknown-freebsd$version --sysroot="$sys" \
            -Wall -Wextra -Werror -O2 -c "$source" -o "$target/$binary.o"
        ld.lld-19 -o "$target/$binary" --dynamic-linker /libexec/ld-elf.so.1 \
            "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$target/$binary.o" \
            "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
    done
    printf '%s: %s\n' "$version" "$output"
done
cc -O2 -Wall -Wextra -Werror -static tests/dev14.2/directories.c -o "$WORK/directories-linux"
cc -O2 -Wall -Wextra -Werror -static tests/dev14.2/v5-read.c -o "$WORK/v5-read-linux"
