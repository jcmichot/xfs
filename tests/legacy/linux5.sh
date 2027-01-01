#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -e
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for d in vtbd0 vtbd1; do
    echo "V5 Linux $d"
    mount -t xfs -o rw /dev/$d /mnt
    /exercise
    umount /mnt
    mount -t xfs -o ro /dev/$d /mnt
    test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
    umount /mnt
done
echo DONE_LINUX5
