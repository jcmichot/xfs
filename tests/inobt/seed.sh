# Linux guest only. Fill exactly 255 V4 inode chunks per target AG.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    for i in $(seq 0 "$last"); do
        mkdir /mnt/d$i
        echo "group$i" >/mnt/d$i/original
    done
    cd /mnt/d$last
    for i in $(seq 1 16318); do : >"seed$i"; done
    ls -li original seed16318
    cd /
    umount /mnt
    echo READY-$drive
done
