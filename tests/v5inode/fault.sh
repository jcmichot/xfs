#!/bin/sh
# Run only inside the isolated FreeBSD guest built by the test harness.
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,stopcommit /dev/vtbd0 /mnt
if ( : > /mnt/last-ag/fault-new ); then
    echo "Expected failure after COMMIT"
    exit 8
fi
umount /mnt
echo DONE_FAULT
