# Debian guest only. Request 300 separated logical writes in a Linux file.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    for i in $(seq 0 "$last"); do
        mkdir /mnt/d$i
        echo "group$i" >/mnt/d$i/original
    done
    f=/mnt/d$last/original
    for i in $(seq 1 299); do
        printf 'LINUX' | dd of="$f" bs=4096 seek=$((2*i)) conv=notrunc 2>/dev/null
    done
    sync
    ls -li "$f"
    umount /mnt
    echo READY-$drive
done
