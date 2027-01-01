#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt
/seed seed 180000
umount /mnt
echo DONE_SEED
