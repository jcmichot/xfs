#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw /dev/vtbd0 /mnt
/exercise release
umount /mnt
echo DONE_release
