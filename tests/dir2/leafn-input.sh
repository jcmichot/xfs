test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for d in vda vdb; do
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$d /mnt
    for i in $(seq 1 740); do : >"/mnt/d3/linux-$i"; done
    rm /mnt/d3/linux-37
    umount /mnt
    echo READY-$d
done
