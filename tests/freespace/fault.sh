#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for dev in vtbd0 vtbd1; do
    case $dev in vtbd0) last=18;; *) last=31;; esac
    mount -t xfs -o rw,v4write,stopcommit /dev/$dev /mnt
    # Allocate a block beyond EOF in an existing file in the fragmented AG.
    if echo HIGH | dd of="/mnt/d$last/original" bs=4096 seek=2 conv=notrunc; then
        exit 8
    fi
    umount /mnt
done
echo DONE_FAULT
