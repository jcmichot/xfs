# Linux guest only. Fill another 128 V4 inode chunks per target AG.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    cd /mnt/d$last
    for i in $(seq 16319 24510); do : >"seed$i"; done
    ls -li original seed24510
    cd /
    umount /mnt
    echo READY-$drive
done
