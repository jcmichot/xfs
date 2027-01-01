# Fill the last inode chunk only in the second fault fixture.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt
for i in $(seq 1 62); do
    : >"/mnt/d31/reserved-$i"
done
umount /mnt
echo READY_FULL
