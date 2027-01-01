#!/bin/sh
set -eu
export PATH=/bin:/sbin:/rescue
test -f /XFS_DISPOSABLE_GUEST
mount -t tmpfs -o size=512m tmpfs /mnt
/xfs_repair -V
for s in v5 v5-bad v4-bad v4-20TB v4-20TiB; do
    echo "BEGIN $s"
    /restore "/fixtures/$s.stream" /mnt/image
    status=0
    /xfs_repair -n -f -m 3500 /mnt/image || status=$?
    echo "REPAIR_RC $s $status"
    case "$s" in
      *-bad)
        test "$status" = 1
        /restore "/fixtures/$s.stream" /mnt/before
        echo "BEFORE_REPAIR $s"
        /changed /mnt/before /mnt/image
        echo "END_BEFORE_REPAIR $s"
        XFS_REPAIR_EXPERIMENTAL_IMAGE=1 /xfs_repair -f -m 3500 /mnt/image
        /xfs_repair -n -f -m 3500 /mnt/image
        echo "CHANGED $s"
        /changed /mnt/before /mnt/image
        echo "END_CHANGED $s"
        rm /mnt/before
        ;;
      *) test "$status" = 0 ;;
    esac
    rm /mnt/image
done
# Deny destructive mode by default and device paths.
if /xfs_repair -f /fixtures/v5.stream; then exit 10; fi
if /xfs_repair -n -f /dev/null; then exit 11; fi
echo REPAIR_NATIVE_PASS
