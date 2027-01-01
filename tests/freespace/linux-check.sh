test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o ro,nouuid,nodev,nosuid /dev/$drive /mnt
    /dir2 "$last" read space
    umount /mnt
    echo READBACK_OK-$drive
done
