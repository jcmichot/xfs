test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    for i in $(seq 0 "$last"); do
        mkdir "/mnt/d$i"
        echo "group$i" >"/mnt/d$i/original"
    done
    /seed "$last" 0
    /seed "$last" 1300
    umount /mnt
    echo READY-$drive
done
