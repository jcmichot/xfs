#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd0 /mnt
/exercise fault a15 write
umount /mnt
echo DONE_FAULT
