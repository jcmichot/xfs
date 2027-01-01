#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -e
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for d in vtbd0 vtbd1; do
    case $d in vtbd0) last=18;; vtbd1) last=31;; esac
    echo "V4 $d last=$last"
    if mount -t xfs -o rw /dev/$d /mnt; then exit 9; fi
    mount -t xfs -o rw,v4write /dev/$d /mnt
    for i in $last 1; do
        echo "WRITE d$i"
        /legacy /mnt/d$i
    done
    umount /mnt
    mount -t xfs -o ro /dev/$d /mnt
    for i in $last 1; do
        test "$(cat /mnt/d$i/data)" = "GROUP$i"
        test "$(cat /mnt/d$i/reuse)" = REUSED
        test "$(dd if=/mnt/d$i/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
    done
    test "$(cat /mnt/link)" = 800
    test "$(dd if=/mnt/sparse bs=4096 skip=58 count=1 2>/dev/null)" = bmap
    umount /mnt
    echo "V4_OK $d"
done
# The third VirtIO disk is a new sparse file in the disposable VM.
test -c /dev/vtbd2
/newfs_xfs -D /dev/vtbd2
mount -t xfs -o rw /dev/vtbd2 /mnt
/exercise
umount /mnt
mount -t xfs -o ro /dev/vtbd2 /mnt
test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
umount /mnt
mount -t xfs -o rw,v4write /dev/vtbd3 /mnt
/span
umount /mnt
echo DONE
