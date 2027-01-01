#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
for drive in vda vdb; do
    mount -t xfs -o ro,nouuid,norecovery,nodev,nosuid "/dev/$drive" /mnt
    /exercise read
    umount /mnt
    echo VERIFIED-$drive
done
