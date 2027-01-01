test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for d in vda vdb vdc vdd; do
    case $d in vda|vdc) last=18;; *) last=31;; esac
    case $d in vda|vdb) seeds=16318;; *) seeds=24510;; esac
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$d /mnt
    test -f /mnt/d$last/recovered
    test -f /mnt/d$last/seed$seeds
    test "$(cat /mnt/d$last/original)" = group$last
    umount /mnt
    echo REPLAY_OK-$d
done
