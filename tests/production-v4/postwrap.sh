#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,v4write /dev/vtbd0 /mnt
/exercise wrap a14 read
/exercise normal a14 read
/exercise normal a15 read
/exercise aligned a14 read
/exercise aligned a15 read
/exercise saturated b15 write
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/exercise saturated b15 read
umount /mnt
echo DONE_POSTWRAP
