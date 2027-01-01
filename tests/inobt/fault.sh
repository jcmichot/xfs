#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for d in vtbd0 vtbd1 vtbd2 vtbd3; do
    case $d in vtbd0|vtbd2) last=18;; *) last=31;; esac
    mount -t xfs -o rw,v4write,stopcommit /dev/$d /mnt
    if (echo -n >"/mnt/d$last/recovered"); then exit 8; fi
    umount /mnt
done
echo DONE_FAULT
