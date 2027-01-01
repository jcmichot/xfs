#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
# First operation forces local-to-block. Second consumes a new inode chunk.
long=$(printf '%0255d' 1)
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd0 /mnt
if (echo -n >"/mnt/d18/$long"); then exit 8; fi
umount /mnt
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd1 /mnt
if (echo -n >/mnt/d31/recovered); then exit 9; fi
umount /mnt
echo DONE_FAULT
