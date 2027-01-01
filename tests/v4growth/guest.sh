#!/bin/sh
# QEMU guest only; raw VirtIO disks backed by private regular files.
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for disk in vtbd0 vtbd1; do
    case "$disk" in vtbd0) last_ag=18;; vtbd1) last_ag=31;; esac
    mount -t xfs -o rw,v4write "/dev/$disk" /mnt
    /bmap-growth "/mnt/d$last_ag" write 4700
    umount /mnt
    mount -t xfs -o ro "/dev/$disk" /mnt
    /bmap-growth "/mnt/d$last_ag" read 4700
    umount /mnt
    echo "BMAP_VOLUME_OK $disk"
done
echo BMAP_BOTH_PASS
