#!/bin/sh
# Replay only the disposable clone attached to the isolated Linux guest.
set -eu
test -f /XFS_DISPOSABLE_GUEST
mount -t xfs -o nouuid,nodev,nosuid /dev/vda /mnt
test -f /mnt/last-ag/fault-new
test "$(stat -c '%s' /mnt/last-ag/fault-new)" = 0
inode_number=$(stat -c '%i' /mnt/last-ag/fault-new)
test "$inode_number" -gt 4294967295
echo "HIGH_CREATE_REPLAY_INODE=$inode_number"
umount /mnt
echo HIGH_CREATE_REPLAY_PASS
