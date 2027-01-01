test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for dev in vda vdb; do
    case $dev in vda) last=18;; *) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$dev /mnt
    test "$(dd if="/mnt/d$last/original" bs=4096 skip=2 count=1 2>/dev/null)" = HIGH
    test -f "/mnt/d$last/anchor"
    umount /mnt
    echo REPLAY_OK-$dev
done
