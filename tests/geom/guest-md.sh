#!/bin/sh
# QEMU guest only. md(4) providers are backed by disposable tmpfs fixtures.
set -eu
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
mount -t tmpfs -o size=512m tmpfs /mnt
for kind in v5-bad v4-bad; do
    /restore "/fixtures/$kind.stream" /mnt/image
    /restore "/fixtures/$kind.stream" /mnt/before
    if [ "$kind" = v5-bad ]; then
        md=$(mdconfig -a -t vnode -f /mnt/image)
        dev="/dev/$md"
        expect 1 md-dirty /xfs_repair -n "$dev"
        expect 2 md-optin /xfs_repair "$dev"
        echo "BEFORE_REPAIR $kind"
        /changed /mnt/before /mnt/image
        echo "END_BEFORE_REPAIR $kind"
        XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair "$dev"
        expect 0 md-verify /xfs_repair -n "$dev"
        mdconfig -d -u "${md#md}"
        expect 0 md-detached /xfs_repair -n -f /mnt/image
    else
        expect 1 image-dirty /xfs_repair -n -f /mnt/image
        echo "BEFORE_REPAIR $kind"
        /changed /mnt/before /mnt/image
        echo "END_BEFORE_REPAIR $kind"
        XFS_REPAIR_EXPERIMENTAL_IMAGE=1 /xfs_repair -f /mnt/image
        expect 0 image-verify /xfs_repair -n -f /mnt/image
    fi
    echo "CHANGED $kind"
    /changed /mnt/before /mnt/image
    echo "END_CHANGED $kind"
    rm /mnt/image /mnt/before
done
umount /mnt
# V4 fixture with 512-byte FS sectors exposed as a 4Kn device.
expect 1 incompatible-sector /xfs_repair -n /dev/vtbd0
expect 1 incompatible-sector-write /usr/bin/env XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair /dev/vtbd0
# A correctly configured but hardware-readonly provider.
expect 0 readonly-check /xfs_repair -n /dev/vtbd1
expect 1 readonly-repair /usr/bin/env XFS_REPAIR_EXPERIMENTAL_GEOM=1 /xfs_repair /dev/vtbd1
echo GEOM_MD_PASS
