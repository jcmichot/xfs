#!/bin/sh
# Debian 13 host. Sparse regular files only, inside a fresh private directory.
set -eu
umask 077
dir=$(mktemp -d "${TMPDIR:-/tmp}/xfs-dev2.XXXXXXXX")
echo "Disposable fixtures in $dir"
cd "$dir"
truncate -s 20000000000000 dec
truncate -s 20T bin
mkfs.xfs -K -l size=64m -m crc=0 -n ftype=0 dec
mkfs.xfs -K -l size=64m -m crc=0 -n ftype=1 -d agcount=32 -i size=512 bin
for v in 14.5 15.2; do
    truncate -s 400M "span$v"
    mkfs.xfs -K -l size=64m -m crc=0 -n ftype=1 -d agcount=4 "span$v"
    truncate -s 20000000000000 "ld$v"
    truncate -s 20T "lb$v"
    for image in "ld$v" "lb$v"; do
        mkfs.xfs -K -l size=64m -m rmapbt=1,reflink=0 -d agsize=256g "$image"
    done
done
truncate -s 20000000000000 v514.5
truncate -s 20T v515.2
