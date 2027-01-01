#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Reproduce the upstream Linux tools used by this test run. This fallback
# is intended only for a Debian 13 amd64 test host with runtime libraries
# installed, but no development headers and no available package mirror.
# It changes no upstream C source or repair algorithms.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private working directory}"
source /etc/os-release
[[ $ID = debian && $VERSION_ID = 13 && $(uname -m) = x86_64 ]]
base=$WORK/debian-tools
mkdir "$base"
base=$(realpath "$base")
for archive in xfsprogs_6.13.0.orig.tar.xz liburcu-0.15.2.tar.bz2; do
    tar -xf "$ROOT/src/xfs_repair/$archive" -C "$base"
done
(
    cd "$base/userspace-rcu-0.15.2"
    ./configure --disable-shared --enable-static --prefix="$base/urcu"
    make -j"${JOBS:-4}" -C src
    make -C include install
    make -C src install
)
mkdir "$base/lib"
# Exact Debian runtime SONAMEs; configuration/link failures are fatal.
for library in uuid blkid inih; do
    runtime=/usr/lib/x86_64-linux-gnu/lib$library.so.1
    test -f "$runtime"
    ln -s "$runtime" "$base/lib/lib$library.so"
done
headers=$ROOT/tests/dev14.3/debian-headers
cd "$base/xfsprogs-6.13.0"
CPPFLAGS="-I$headers -I$base/urcu/include" \
LDFLAGS="-L$base/lib -L$base/urcu/lib" \
    ./configure --disable-gettext --disable-scrub --disable-shared --enable-static --disable-libicu
# The minimal local dependency headers do not transitively include time.h
# and sys/time.h. Add those standard headers through the build flags.
sed -i '/^CFLAGS =/s/$/ -D_GNU_SOURCE -include time.h -include sys\/time.h/' include/builddefs
C_INCLUDE_PATH="$headers:$base/urcu/include" \
CPLUS_INCLUDE_PATH="$headers:$base/urcu/include" \
LIBRARY_PATH="$base/lib:$base/urcu/lib" make -j"${JOBS:-4}"
mkdir "$base/bin"
for path in mkfs/mkfs.xfs repair/xfs_repair db/xfs_db; do
    ln -s "$base/xfsprogs-6.13.0/$path" "$base/bin/${path##*/}"
    "$base/xfsprogs-6.13.0/$path" -V
done
printf 'Add %s/bin to PATH\n' "$base"
