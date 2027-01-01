#!/bin/sh
# One private image and no network. Never run this script on a host.
set -eu
/bin/busybox --install -s /bin
export PATH=/bin
trap 'echo RECOVERY_FAILED; poweroff -f' EXIT
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
# LOAD_MODULES
sleep 1
mount -t xfs -o rw,nouuid,nodev,nosuid,noexec /dev/vda /mnt
# TEST_ONLY
sync
umount /mnt
echo RECOVERY_UNMOUNTED
trap - EXIT
poweroff -f
