# Linux guest only. Both inputs are read-only FreeBSD outputs.
test -f /XFS_DISPOSABLE_GUEST || exit 99
for drive in vda vdb; do
    mount -t xfs -o ro,norecovery,nouuid,nodev,nosuid /dev/$drive /mnt
    test "$(stat -c %s /mnt/check)" = 17592186048547
    test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
    i=0
    while [ $i -lt 55 ]; do
        test "$(stat -c %s /mnt/g$i)" = 4096
        i=$((i+1))
    done
    umount /mnt
    echo VERIFIED-$drive
done
