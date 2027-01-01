#!/bin/sh
# QEMU guest only. Every vtbd provider is a disposable raw file.
set -eu
set -o pipefail
export PATH=/bin:/sbin:/rescue
test -f /XFS_DISPOSABLE_GUEST
expect()
{
    want=$1
    label=$2
    shift 2
    status=0
    "$@" || status=$?
    echo "EXPECT $label $want $status"
    [ "$status" = "$want" ]
}
hash()
{
    /rescue/dd if="$1" bs=65536 2>/dev/null | /sbin/sha256 -q
}
echo START_GEOM
/xfs_repair -V
# V4 raw disk, V5 GPT partition, V5 4Kn raw disk.
for dev in /dev/vtbd0 /dev/vtbd1p1 /dev/vtbd3; do
    echo "BEGIN $dev"
    before=$(hash "$dev")
    expect 1 "dirty-$dev" /xfs_repair -n "$dev"
    after=$(hash "$dev")
    [ "$before" = "$after" ]
    echo "NO_MODIFY_UNCHANGED $dev $after"
    expect 2 "no-optin-$dev" /xfs_repair "$dev"
    expect 0 "repair-$dev" /usr/bin/env XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair "$dev"
    expect 0 "verify-$dev" /xfs_repair -n "$dev"
done
# GPT parent is not an XFS volume. Even no-modify must refuse the disk.
expect 1 parent-disk /xfs_repair -n /dev/vtbd1
expect 1 parent-disk-write /usr/bin/env XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair /dev/vtbd1
# GEOM aliases resolve to the already qualified provider.
expect 0 gpt-alias /xfs_repair -n /dev/gpt/xfsgeom
expect 1 not-a-geom /xfs_repair -n /dev/null
expect 1 force-file-on-device /xfs_repair -n -f /dev/vtbd0
expect 2 dangerous /xfs_repair -n -d /dev/vtbd0
expect 2 forced-log /xfs_repair -n -L /dev/vtbd0
# A separate descriptor held open by a different process must count as busy.
exec 8</dev/vtbd2
expect 1 busy-reader /xfs_repair -n /dev/vtbd2
expect 1 busy-reader-write /usr/bin/env XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair /dev/vtbd2
exec 8<&-
expect 0 reader-released /xfs_repair -n /dev/vtbd2
exec 8<>/dev/vtbd2
expect 1 busy-writer /xfs_repair -n /dev/vtbd2
exec 8>&-
# Refuse both RO and RW mounts, including mounts via the GPT alias.
kldload /xfs.ko
mount -t xfs -o ro /dev/gpt/xfsgeom /mnt
expect 1 mounted-ro /xfs_repair -n /dev/vtbd1p1
expect 1 mounted-ro-write /usr/bin/env XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair /dev/vtbd1p1
umount /mnt
expect 0 unmounted-gpt /xfs_repair -n /dev/vtbd1p1
mount -t xfs -o rw /dev/vtbd2 /mnt
expect 1 mounted-rw /xfs_repair -n /dev/vtbd2
expect 1 mounted-rw-write /usr/bin/env XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair /dev/vtbd2
umount /mnt
expect 0 unmounted-rw /xfs_repair -n /dev/vtbd2
echo GEOM_SMALL_PASS
