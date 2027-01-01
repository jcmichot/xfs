#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Build the test programs and kernel modules using prepared sysroots.
# See tests/v4trim/lab/env.example for matching dependencies.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private working directory}" "${D:?FreeBSD sysroots}"
cd "$ROOT"
cc -O2 -Wall -Wextra -Werror -static tests/dev14.2/window.c -o "$WORK/window-linux"
cc -O2 -Wall -Wextra -Werror -static tests/dev14.2/directories.c -o "$WORK/directories-linux"
cc -O2 -Wall -Wextra -Werror -static tests/dev14.2/v5-read.c -o "$WORK/v5-read-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    output=$(KERNEL_SRC="$D/src$version/usr/src/sys" SYSROOT="$sys" \
        VNODE_HEADERS="$D/obj$version" bash tests/legacy/cross-build.sh "$version")
    target=$WORK/window-$version
    mkdir -p "$target"
    for file in xfs.ko newfs_xfs; do
        ln -sfn "$output/$file" "$target/$file"
    done
    ln -sfn "$output/exercise" "$target/large-exercise"
    for program in window directories v5-read; do
        clang-19 -target x86_64-unknown-freebsd$version --sysroot="$sys" \
            -Wall -Wextra -Werror -O2 -c "tests/dev14.2/$program.c" -o "$target/$program.o"
        binary=$program
        [[ $program != window ]] || binary=exercise
        ld.lld-19 -o "$target/$binary" --dynamic-linker /libexec/ld-elf.so.1 \
            "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$target/$program.o" \
            "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
    done
    printf '%s: %s\n' "$version" "$output"
done
