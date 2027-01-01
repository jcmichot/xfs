#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for d in vtbd0 vtbd1; do
    case $d in vtbd0) last=18;; *) last=31;; esac
    mount -t xfs -o rw,v4write /dev/$d /mnt
    /dir2 "$last" write space
    umount /mnt
    mount -t xfs -o ro /dev/$d /mnt
    /dir2 "$last" read space
    umount /mnt
    echo V4_OK-$d
done
echo DONE_SPACE
