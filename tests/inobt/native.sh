#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for d in vtbd0 vtbd1 vtbd2 vtbd3; do
    case $d in vtbd0|vtbd2) last=18;; *) last=31;; esac
    case $d in vtbd0|vtbd1) seeds=16318;; *) seeds=24510;; esac
    echo "V4 $d $last $seeds"
    mount -t xfs -o rw,v4write /dev/$d /mnt
    /dir2 "$last" write "$seeds"
    umount /mnt
    mount -t xfs -o ro /dev/$d /mnt
    /dir2 "$last" read "$seeds"
    umount /mnt
done
/newfs_xfs -D /dev/vtbd4
mount -t xfs -o rw /dev/vtbd4 /mnt
/exercise
umount /mnt
echo DONE_INOBT
