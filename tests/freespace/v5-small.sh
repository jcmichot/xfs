#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
/newfs_xfs -D /dev/vtbd0
mount -t xfs -o rw /dev/vtbd0 /mnt
/exercise
umount /mnt
echo DONE_V5SMALL
