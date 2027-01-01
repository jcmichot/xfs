#!/bin/sh
# QEMU guest, disposable copies with last-AG corruptions.
set -eu
export PATH=/bin:/sbin:/rescue
test -f /XFS_DISPOSABLE_GUEST
/xfs_repair -V
for dev in /dev/vtbd0 /dev/vtbd1 /dev/vtbd2 /dev/vtbd3; do
    echo "BEGIN_LARGE_REPAIR $dev"
    status=0
    /xfs_repair -n -m 3500 "$dev" || status=$?
    echo "LARGE_DIRTY_RC $dev $status"
    [ "$status" = 1 ]
    XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair -m 3500 "$dev"
    echo "GEOM_LARGE_REPAIRED $dev"
    /xfs_repair -n -m 3500 "$dev"
    echo "GEOM_LARGE_VERIFY_OK $dev"
done
echo GEOM_LARGE_REPAIR_PASS
