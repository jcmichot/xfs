# Linux guest. Prepare a Leaf1 exactly at its entry capacity.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    for i in $(seq 1 505); do : >"/mnt/d$last/linux-$i"; done
    umount /mnt
    echo READY-$drive
done
