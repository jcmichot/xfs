#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}"
source_file=$ROOT/tests/dev14.11/da.c
cc -O2 -Wall -Wextra -Werror -static "$source_file" -o "$WORK/da-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    mkdir -p "$build"
    for probe in da da-verify; do
        options=()
        if [[ $probe == da-verify ]]; then
            options+=('-DTARGET_FILE="/all-targets"')
        fi
        clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
            -Wall -Wextra -Werror -O2 "${options[@]}" -c "$source_file" -o "$build/$probe.o"
        ld.lld-19 -o "$build/$probe" --dynamic-linker /libexec/ld-elf.so.1 \
            "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/$probe.o" \
            "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
    done
done
source_file=$ROOT/tests/dev14.11/root.c
cc -O2 -Wall -Wextra -Werror -static "$source_file" -o "$WORK/root-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source_file" -o "$build/root.o"
    ld.lld-19 -o "$build/root" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/root.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
source_file=$ROOT/tests/dev14.11/da-fault.c
cc -O2 -Wall -Wextra -Werror -static "$source_file" -o "$WORK/da-fault-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source_file" -o "$build/da-fault.o"
    ld.lld-19 -o "$build/da-fault" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/da-fault.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
source_file=$ROOT/tests/dev14.11/empty.c
cc -O2 -Wall -Wextra -Werror -static "$source_file" -o "$WORK/empty-linux"
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
        -Wall -Wextra -Werror -O2 -c "$source_file" -o "$build/empty.o"
    ld.lld-19 -o "$build/empty" --dynamic-linker /libexec/ld-elf.so.1 \
        "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/empty.o" \
        "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
done
