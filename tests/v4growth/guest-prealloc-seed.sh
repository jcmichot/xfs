#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
for drive in vda vdb; do
    case "$drive" in vda) last_ag=18;; vdb) last_ag=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid "/dev/$drive" /mnt
    /prealloc-seed "/mnt/d$last_ag"
    umount /mnt
done
