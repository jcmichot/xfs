test -f /XFS_DISPOSABLE_GUEST || exit 99
set -eu
for d in vda vdb vdc vdd vde; do
    mount -t xfs -o ro,norecovery,nouuid,nodev,nosuid /dev/$d /mnt
    case $d in vda|vdc) last=18;; *) last=31;; esac
    case $d in vda|vdb) seeds=16318;; *) seeds=24510;; esac
    if test "$d" = vde; then
        test "$(stat -c %s /mnt/check)" = 17592186048547
        test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
    else
        /dir2 "$last" read "$seeds"
    fi
    umount /mnt
    echo VERIFIED-$d
done
