#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for drive in vtbd0 vtbd1; do
    mount -t xfs -o rw,stopcommit "/dev/$drive" /mnt
    if echo HIGH | dd of=/mnt/last-ag/fault bs=4096 seek=2 conv=notrunc; then
        exit 8
    fi
    umount /mnt
done
echo DONE_FAULT
