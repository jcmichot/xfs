#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -e
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd0 /mnt
if (echo -n > /mnt/d18/created); then exit 7; fi
umount /mnt
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd1 /mnt
if echo -n FINAL | dd of=/mnt/d31/data bs=4096 seek=4294967297 conv=notrunc; then exit 8; fi
umount /mnt
echo DONE_FAULT
