test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for d in vda vdb vdc vdd; do
    mount -t xfs -o ro,norecovery,nouuid,nodev,nosuid /dev/$d /mnt
    if test "$d" = vdd; then
        test "$(stat -c %s /mnt/span)" = 110100480
    else
        test "$(stat -c %s /mnt/check)" = 17592186048547
        test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
        for i in $(seq 0 54); do test "$(stat -c %s /mnt/g$i)" = 4096; done
    fi
    umount /mnt
    echo VERIFIED-$d
done
