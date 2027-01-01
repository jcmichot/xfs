# Debian guest only, with six host-enforced read-only drives.
test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for drive in vda vdb vdc vdd vde vdf; do
    mount -t xfs -o ro,norecovery,nouuid,nodev,nosuid /dev/$drive /mnt
    case $drive in
        vda|vdd) last=18;;
        vdb|vde) last=31;;
        *) last=0;;
    esac
    if test "$last" -gt 0; then
        for i in 1 "$last"; do
            test "$(cat /mnt/d$i/data)" = "GROUP$i"
            test "$(cat /mnt/d$i/reuse)" = REUSED
        done
        set -- /mnt/d1/check /mnt/d$last/check
    else
        i=0
        while [ $i -lt 55 ]; do
            test "$(stat -c %s /mnt/g$i)" = 4096
            i=$((i+1))
        done
        set -- /mnt/check
    fi
    for f; do
        test "$(stat -c %s "$f")" = 17592186048547
        test "$(dd if="$f" bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
    done
    umount /mnt
    echo VERIFIED-$drive
done
