#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
/newfs_xfs -D /dev/vtbd0
mount -t xfs -o rw /dev/vtbd0 /mnt
/rename_test seed
/links_test promotion
/links_test run
# Native base-system archive copying, preserving ownership, times, modes
# and both kinds of links. No third-party package is required.
mount -t tmpfs tmpfs /tmp
mkdir /tmp/fixture /mnt/archive
mkdir /tmp/fixture/sub
echo archive-copy > /tmp/fixture/source
ln /tmp/fixture/source /tmp/fixture/sub/alias
ln -s ../source /tmp/fixture/sub/relative
ln -s /missing /tmp/fixture/dangling
chmod 0640 /tmp/fixture/source
touch -t 202311142213 /tmp/fixture/source
(cd /tmp/fixture && pax -rw -pe . /mnt/archive)
test "$(cat /mnt/archive/sub/alias)" = archive-copy
test "$(cat /mnt/archive/sub/relative)" = archive-copy
test "$(readlink /mnt/archive/dangling)" = /missing
test "$(stat -f %i /mnt/archive/source)" = "$(stat -f %i /mnt/archive/sub/alias)"
test "$(stat -f %p /mnt/archive/source)" = "$(stat -f %p /tmp/fixture/source)"
test "$(stat -f %m /mnt/archive/source)" = "$(stat -f %m /tmp/fixture/source)"
echo PAX_OK
umount /tmp
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/links_test read
umount /mnt
echo DONE_DEV141
