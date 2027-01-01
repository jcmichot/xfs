#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for d in vtbd3 vtbd4 vtbd0 vtbd1 vtbd2; do
    opts=rw,v4write
    version=v4
    case $d in
        vtbd3) path=/mnt/d18; version=deep;;
        vtbd4) path=/mnt/d31; version=deep;;
        vtbd0) path=/mnt/d18;;
        vtbd1) path=/mnt/d31;;
        vtbd2) path=/mnt; opts=rw; version=v5;;
    esac
    echo "TEST $d $path"
    mount -t xfs -o "$opts" /dev/$d /mnt
    /frag "$path" write "$version"
    umount /mnt
    mount -t xfs -o ro /dev/$d /mnt
    /frag "$path" read "$version"
    umount /mnt
    echo "PASS $d"
done
echo DONE_FRAG
