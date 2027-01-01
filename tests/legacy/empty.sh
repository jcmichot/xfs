# Fixture preparation inside the isolated Debian guest.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt
test "$(cat /mnt/d18/data)" = group18
rm /mnt/d18/data
umount /mnt
echo EMPTY_OK
