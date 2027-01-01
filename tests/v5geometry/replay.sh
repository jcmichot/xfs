#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
for drive in vda vdb; do
    mount -t xfs -o rw,nouuid,nodev,nosuid "/dev/$drive" /mnt
    test "$(dd if=/mnt/last-ag/fault bs=4096 skip=2 count=1 2>/dev/null)" = HIGH
    umount /mnt
    echo REPLAY_OK-$drive
done
