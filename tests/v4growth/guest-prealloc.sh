#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for drive in vtbd0 vtbd1; do
    case "$drive" in vtbd0) last_ag=18;; vtbd1) last_ag=31;; esac
    mount -t xfs -o rw,v4write "/dev/$drive" /mnt
    /prealloc-test "/mnt/d$last_ag" write
    umount /mnt
    mount -t xfs -o ro "/dev/$drive" /mnt
    /prealloc-test "/mnt/d$last_ag" read
    umount /mnt
done
echo PREALLOC_BOTH_PASS
