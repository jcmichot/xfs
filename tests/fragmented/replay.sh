# Only for the disposable fault clones.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt
test "$(stat -c %s /mnt/d18/original)" = 17592186073094
test "$(dd if=/mnt/d18/original bs=4096 skip=4294967303 count=1 2>/dev/null)" = REPLAY
umount /mnt
echo RECOVERED_BMAP
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vdb /mnt
test -f /mnt/d31/original && test "$(stat -c %s /mnt/d31/original)" = 0 || exit 8
umount /mnt
echo RECOVERED_TRUNCATE
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vdc /mnt
test "$(stat -c %s /mnt/d18/original)" = 17592186073092
test "$(dd if=/mnt/d18/original bs=4096 skip=4294967303 count=1 2>/dev/null)" = DEEP
umount /mnt
echo RECOVERED_DEEP
