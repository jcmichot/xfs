#!/bin/sh
# QEMU guest, disposable Linux-created V5 copies with last-AG corruptions.
set -eu
export PATH=/bin:/sbin:/rescue
test -f /XFS_DISPOSABLE_GUEST
/xfs_repair -V
for dev in /dev/vtbd0 /dev/vtbd1; do
    echo "BEGIN_LINUX_V5 $dev"
    status=0
    /xfs_repair -n -m 3500 "$dev" || status=$?
    echo "LINUX_V5_DIRTY_RC $dev $status"
    [ "$status" = 1 ]
    XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair -m 3500 "$dev"
    /xfs_repair -n -m 3500 "$dev"
    echo "GEOM_LINUX_V5_REPAIRED $dev"
done
echo GEOM_LINUX_V5_PASS
