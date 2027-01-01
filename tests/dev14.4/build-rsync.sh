#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Build unmodified upstream rsync for the two disposable guest sysroots.
# Install nothing on the host. ACLs, xattrs and optional compression/checksum
# libraries are disabled; the requested -av and -avH features remain enabled.
set -euo pipefail
: "${D:?sysroots}" "${RSYNC_BUILD:?new private build directory}"
mkdir -p "$RSYNC_BUILD"
cd "$RSYNC_BUILD"
archive=rsync-3.4.1.tar.gz
if [[ ! -f $archive ]]; then
    curl -fL https://download.samba.org/pub/rsync/src/"$archive" -o "$archive"
fi
echo "2924bcb3a1ed8b551fc101f740b9f0fe0a202b115027647cf69850d65fd88c52  $archive" | sha256sum -c
for version in 14.5 15.2; do
    mkdir "$version"
    tar -xzf "$archive" -C "$version" --strip-components=1
    (
        cd "$version"
        export CC="clang-19 -target x86_64-unknown-freebsd$version --sysroot=$D/vm$version -fuse-ld=lld-19"
        export CFLAGS=-O2 AR=ar RANLIB=ranlib
        ./configure --host=x86_64-unknown-freebsd"$version" --build=x86_64-linux-gnu \
            --disable-xxhash --disable-zstd --disable-lz4 --disable-openssl \
            --disable-acl-support --disable-xattr-support --disable-iconv \
            --with-included-popt --with-included-zlib --disable-md5-asm \
            --disable-roll-asm --disable-roll-simd > "../configure-$version.log" 2>&1
        make -j4 > "../build-$version.log" 2>&1
    )
done
