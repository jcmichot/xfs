test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for d in vda vdb; do
    case $d in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$d /mnt
    /deep /mnt/d$last/original
    umount /mnt
done
