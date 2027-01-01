#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw /dev/vtbd0 /mnt
/links_test run
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/links_test read
umount /mnt
echo DONE_DEV141
