test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
long=$(printf '%0255d' 1)
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt
test -f "/mnt/d18/$long"
test "$(cat /mnt/d18/original)" = group18
umount /mnt
echo REPLAY_PROMOTION_OK
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vdb /mnt
test -f /mnt/d31/recovered
test "$(cat /mnt/d31/original)" = group31
for i in $(seq 1 62); do test -f "/mnt/d31/reserved-$i"; done
umount /mnt
echo REPLAY_CHUNK_OK
