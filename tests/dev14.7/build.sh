#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Build the independent RMAP and rsync test probes.
# First run tests/dev14.2/build.sh, tests/dev14.5/build.sh and
# tests/dev14.6/build.sh to produce matching normal kernel modules.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private build directory}" "${D:?FreeBSD sysroots}"
cd "$ROOT"
for program in sparse-rsync open-unlink; do
    cc -O2 -Wall -Wextra -Werror -static "tests/dev14.7/$program.c" -o "$WORK/$program-linux"
done
for version in 14.5 15.2; do
    sys=$D/vm$version
    build=$WORK/window-$version
    test -d "$build"
    for program in sparse-rsync open-unlink; do
        clang-19 -target x86_64-unknown-freebsd"$version" --sysroot="$sys" \
            -Wall -Wextra -Werror -O2 -c "tests/dev14.7/$program.c" -o "$build/$program.o"
        ld.lld-19 -o "$build/$program" --dynamic-linker /libexec/ld-elf.so.1 \
            "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$build/$program.o" \
            "$sys/lib/libc.so.7" "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
    done
    sha256sum "$(readlink -f "$build/xfs.ko")"
done | tee "$WORK/modules.sha256"
cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror \
    tests/dev14.7/rmap-ag.c -o "$WORK/rmap-ag"
# LeakSanitizer cannot attach in some sandboxed builds. The probe makes
# no heap allocations; keep address and undefined-behaviour checks on.
ASAN_OPTIONS=detect_leaks=0 "$WORK/rmap-ag" | tee "$WORK/rmap-ag.txt"
