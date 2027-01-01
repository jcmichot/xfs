#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,v4write /dev/vtbd0 /mnt
/exercise saturated a15 write
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/exercise saturated a15 read
umount /mnt
echo DONE_SATURATED
