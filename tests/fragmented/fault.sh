#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd0 /mnt
if printf REPLAY | dd of=/mnt/d18/original bs=4096 seek=4294967303 conv=notrunc; then exit 8; fi
umount /mnt
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd1 /mnt
if (echo -n > /mnt/d31/original); then exit 9; fi
umount /mnt
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd3 /mnt
if printf DEEP | dd of=/mnt/d18/original bs=4096 seek=4294967303 conv=notrunc; then exit 10; fi
umount /mnt
echo DONE_FAULT
