#!/bin/sh
set -eu
export PATH=/bin:/sbin:/rescue
test -f /XFS_DISPOSABLE_GUEST
mount -t tmpfs -o size=512m tmpfs /mnt
/xfs_repair -V
for s in v5-20TB v5-20TiB; do
    echo "BEGIN $s"
    /restore "/fixtures/$s.stream" /mnt/image
    /xfs_repair -n -f -m 3500 /mnt/image
    echo "REPAIR_RC $s 0"
    rm /mnt/image
done
echo REPAIR_NATIVE_PASS
