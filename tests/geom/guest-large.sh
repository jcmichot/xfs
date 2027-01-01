#!/bin/sh
# QEMU guest only, four readonly virtual drives with disposable XFS images.
set -eu
export PATH=/bin:/sbin:/rescue
test -f /XFS_DISPOSABLE_GUEST
/xfs_repair -V
for dev in /dev/vtbd0 /dev/vtbd1 /dev/vtbd2 /dev/vtbd3; do
    echo "BEGIN_LARGE $dev"
    /xfs_repair -n -m 3500 "$dev"
    echo "GEOM_LARGE_OK $dev"
done
echo GEOM_LARGE_PASS
