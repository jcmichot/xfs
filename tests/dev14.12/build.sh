#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Build the two userland probes for a private guest test directory.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}"
entry_count=${ENTRY_COUNT:-280000}
case "$entry_count" in 280000|600) ;; *) exit 2 ;; esac
tests=$ROOT/tests/dev14.12
cc -O2 -Wall -Wextra -Werror -static "$tests/shrink.c" -o "$WORK/shrink-linux"
cc -O2 -Wall -Wextra -Werror -static -DENTRY_COUNT="$entry_count" \
    "$tests/da5.c" -o "$WORK/da-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    mkdir -p "$build"
    compile_probe() {
        local source=$1 output=$2
        shift 2
        clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
            -Wall -Wextra -Werror -O2 "$@" -c "$source" -o "$build/$output.o"
        ld.lld-19 -o "$build/$output" --dynamic-linker /libexec/ld-elf.so.1 \
            "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/$output.o" \
            "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
    }
    compile_probe "$tests/shrink.c" shrink
    compile_probe "$tests/da5.c" da -DENTRY_COUNT="$entry_count"
    compile_probe "$tests/da5.c" da-verify -DENTRY_COUNT="$entry_count" '-DTARGET_FILE="/all-targets"'
done
