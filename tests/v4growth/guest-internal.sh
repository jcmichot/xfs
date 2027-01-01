#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,v4write /dev/vtbd0 /mnt
# The two disposable fixtures use different final AG numbers.
if test -d /mnt/d31; then
    last_ag=31
else
    last_ag=18
fi
/bmap-growth "/mnt/d$last_ag" write 35000
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/bmap-growth "/mnt/d$last_ag" read 35000
umount /mnt
echo BMAP_INTERNAL_PASS
