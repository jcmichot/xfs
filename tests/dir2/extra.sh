#!/bin/sh
# Use a fresh blank third guest disk for the native formatter.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
/newfs_xfs -D /dev/vtbd2
for d in vtbd0 vtbd1 vtbd2; do
    echo "V5 $d"
    mount -t xfs -o rw /dev/$d /mnt
    /exercise
    umount /mnt
    mount -t xfs -o ro /dev/$d /mnt
    test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
    umount /mnt
done
mount -t xfs -o rw,v4write /dev/vtbd3 /mnt
/span
umount /mnt
echo DONE_EXTRA
