#!/bin/sh
# Use a clean, disposable copy of the metadata regression image.
set -eu
test -f /XFS_DISPOSABLE_GUEST || exit 99
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,stopcommit /dev/vtbd0 /mnt
/metadata fault
umount /mnt
mount -t xfs -o rw,recovercore /dev/vtbd0 /mnt
/metadata recover
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/metadata recover
umount /mnt
echo DONE_METADATA_RECOVERY
