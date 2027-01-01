#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Matching FreeBSD kernel/sysroot cross-build and independent guest verifiers.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?new private guest directory}" "${D:?sysroots}"
bash "$ROOT/tests/dev14.3/build.sh"
cd "$ROOT"
for name in verify-rsync move-v4 window; do
    source="tests/dev14.4/$name.c"
    binary=$name
    if [[ $name = window ]]; then
        source=tests/dev14.2/window.c
        binary=exercise
    fi
    cc -O2 -Wall -Wextra -Werror -static "$source" -o "$WORK/$name-linux"
    for version in 14.5 15.2; do
        sys=$D/vm$version
        build=$WORK/window-$version
        clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
            -Wall -Wextra -Werror -O2 -c "$source" -o "$build/$name.o"
        ld.lld-19 -o "$build/$binary" --dynamic-linker /libexec/ld-elf.so.1 \
            "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/$name.o" \
            "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
    done
done
