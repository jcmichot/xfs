# Debian guest only. Recover two intentionally interrupted V4 transactions.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt
test -f /mnt/d18/created
test ! -s /mnt/d18/created
umount /mnt
echo REPLAY_CREATE_OK
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vdb /mnt
test "$(stat -c %s /mnt/d31/data)" = 17592186048517
test "$(dd if=/mnt/d31/data bs=4096 skip=4294967297 count=1 2>/dev/null)" = FINAL
umount /mnt
echo REPLAY_ALLOC_OK
