#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
mount -t xfs -o ro,nouuid,norecovery,nodev,nosuid /dev/vda /mnt
if test -f /mnt/d31/growth-bmap; then
    last_ag=31
else
    last_ag=18
fi
/bmap-growth "/mnt/d$last_ag" read 35000
umount /mnt
echo LINUX_INTERNAL_OK
