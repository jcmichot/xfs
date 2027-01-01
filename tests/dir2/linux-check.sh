test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for d in vda vdb vdc; do
    mount -t xfs -o ro,norecovery,nouuid,nodev,nosuid /dev/$d /mnt
    case $d in
        vda) /dir2 18 read;;
        vdb) /dir2 31 read;;
        vdc)
            test "$(stat -c %s /mnt/check)" = 17592186048547
            test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
            for i in $(seq 0 54); do test "$(stat -c %s /mnt/g$i)" = 4096; done;;
    esac
    umount /mnt
    echo VERIFIED-$d
done
