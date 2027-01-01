#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST || exit 99
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
/newfs_xfs -D /dev/vtbd0
mount -t xfs -o rw /dev/vtbd0 /mnt
name=$(printf '%0180d' 1)
i=0
while [ "$i" -lt 200 ]; do
    mkdir /mnt/d$i
    echo first > /mnt/d$i/a$name
    echo second > /mnt/d$i/b$name
    i=$((i+1))
    if [ $((i%25)) = 0 ]; then echo promoted=$i; fi
done
mkdir /mnt/check
# 6-byte header plus 8 bytes of overhead for each 160/153-byte name.
a=$(printf '%0160d' 1)
b=$(printf '%0153d' 2)
echo A > /mnt/check/$a
echo B > /mnt/check/$b
ls -lid /mnt/check
echo OK > /mnt/check/test3
ls -lid /mnt/check
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
test "$(cat /mnt/check/test3)" = OK
test "$(cat /mnt/check/$a)" = A
test "$(cat /mnt/check/$b)" = B
umount /mnt
echo DONE_PROMOTION
