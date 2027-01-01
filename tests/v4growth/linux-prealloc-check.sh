#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
for drive in vda vdb; do
    case "$drive" in vda) last_ag=18;; vdb) last_ag=31;; esac
    mount -t xfs -o ro,nouuid,norecovery,nodev,nosuid "/dev/$drive" /mnt
    /prealloc-test "/mnt/d$last_ag" read
    umount /mnt
    echo "LINUX_PREALLOC_OK $drive"
done
