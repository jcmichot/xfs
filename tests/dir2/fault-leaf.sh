#!/bin/sh
# A 255-byte name also forces a fourth data block on these inputs.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
long=$(printf '%0255d' 1)
for drive in vtbd0 vtbd1; do
    case $drive in vtbd0) last=18;; vtbd1) last=31;; esac
    mount -t xfs -o rw,v4write,stopcommit /dev/$drive /mnt
    if (echo -n >"/mnt/d$last/$long"); then exit 8; fi
    umount /mnt
done
echo DONE_FAULT
