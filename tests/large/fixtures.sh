#!/bin/sh
# Create only new regular files in a private directory on a sparse-capable FS.
set -eu
umask 077
dir=$(mktemp -d ./xfs-images.XXXXXXXX)
echo "$dir"
cd "$dir"
mkdir second
for layout in . second; do
    truncate -s 20000000000000 "$layout/dec"
    truncate -s 21990232555520 "$layout/bin"
    set --
    if [ "$layout" = second ]; then
        set -- -d agcount=32 -i size=512
    fi
    mkfs.xfs -K -l size=64m -m crc=0 -n ftype=0 "$@" "$layout/dec"
    mkfs.xfs -K -l size=64m -m crc=0 -n ftype=1 "$@" "$layout/bin"
    for v in 14.5 15.2; do
        size=21990232555520
        if [ "$layout" = second ]; then size=20000000000000; fi
        truncate -s "$size" "$layout/v5$v"
    done
done
