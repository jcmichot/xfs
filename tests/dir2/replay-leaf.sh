test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
long=$(printf '%0255d' 1)
for drive in vda vdb; do
    case $drive in vda) last=18;; vdb) last=31;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    test -f "/mnt/d$last/$long"
    test "$(cat /mnt/d$last/original)" = "group$last"
    for i in $(seq 1 505); do test -f "/mnt/d$last/linux-$i"; done
    umount /mnt
    echo REPLAY_LEAF_OK-$drive
done
