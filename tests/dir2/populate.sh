# Debian guest. Leave the last AG shortform, another block and another Leaf1.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    for i in $(seq 0 "$last"); do
        mkdir /mnt/d$i
        echo "group$i" >/mnt/d$i/original
    done
    for i in $(seq 1 36); do echo "$i" >/mnt/d1/linux-$i; done
    for i in $(seq 1 170); do echo "$i" >/mnt/d2/linux-$i; done
    rm /mnt/d1/linux-7 /mnt/d2/linux-37
    sync
    ls -li /mnt/d$last/original
    umount /mnt
    echo READY-$drive
done
