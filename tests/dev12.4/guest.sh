#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST || exit 99
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
/newfs_xfs -D /dev/vtbd0
mount -t xfs -o rw /dev/vtbd0 /mnt
/rename_test write
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/rename_test read
umount /mnt
echo DONE_RENAME_TEST
