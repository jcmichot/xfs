# Debian guest. All five raw images are read-only at the hypervisor.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb vdc vdd vde; do
    mount -t xfs -o ro,norecovery,nouuid,nodev,nosuid /dev/$drive /mnt
    case $drive in
        vda|vdd) path=/mnt/d18;;
        vdb|vde) path=/mnt/d31;;
        vdc) path=/mnt;;
    esac
    case $drive in
        vdd|vde)
            test "$(stat -c %s "$path/original")" = "$((17592186073126 + 598 * 4096))"
            test "$(dd if="$path/original" bs=4096 skip=3600 count=1 2>/dev/null | dd bs=1 count=4 2>/dev/null)" = EDIT
            test "$(dd if="$path/original" bs=4096 skip=4294967901 count=1 2>/dev/null | dd bs=1 skip=31 count=2 2>/dev/null)" = TA
            umount /mnt
            echo VERIFIED-$drive
            continue;;
    esac
    if test "$drive" != vdc; then
        test "$(stat -c %s "$path/original")" = 17592186073127
        test "$(dd if="$path/original" bs=4096 skip=4294967303 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGHTAIL
        test "$(dd if="$path/original" bs=4096 skip=21 count=1 2>/dev/null | dd bs=1 skip=17 count=4 2>/dev/null)" = INIT
        test "$(stat -c %s "$path/collapse")" = 16384
        test "$(dd if="$path/collapse" bs=4096 skip=2 count=1 2>/dev/null | dd bs=1 count=2 2>/dev/null)" = TE
        last=1040
    else
        last=78
    fi
    test "$(dd if="$path/fragment" bs=4096 skip="$last" count=1 2>/dev/null)" = DATA
    test "$(stat -c %s "$path/fragment")" = "$((last * 4096 + 4))"
    umount /mnt
    echo VERIFIED-$drive
done
