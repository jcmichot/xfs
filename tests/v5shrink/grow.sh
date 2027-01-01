#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw /dev/vtbd0 /mnt
/exercise grow
umount /mnt
echo DONE_GROW
