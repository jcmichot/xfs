#!/bin/sh
test -f /XFS_DISPOSABLE_GUEST || exit 99
# QEMU guest only. First two devices are write-protected by the host.
set -e
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
for d in vtbd0 vtbd1;do
 echo "START $d"
 mount -r -t xfs /dev/$d /mnt
 i=0
 while [ $i -lt 48 ];do
   read -r value </mnt/d$i/data
   test "$value" = "group$i"
   i=$((i+1))
 done
 echo GROUPS_OK
 test "$(cat /mnt/link)" = 800
 test "$(cat /mnt/many/name1)" = 1
 test "$(dd if=/mnt/sparse bs=4096 skip=58 count=1 2>/dev/null)" = bmap
 ls /mnt/many >/dev/null
 umount /mnt
 echo "READ_OK $d"
done
# The third VirtIO disk is a new sparse file in the disposable VM.
test -c /dev/vtbd2
/newfs_xfs -D /dev/vtbd2
mount -t xfs -o rw /dev/vtbd2 /mnt
/exercise
umount /mnt
mount -t xfs -o ro /dev/vtbd2 /mnt
test "$(dd if=/mnt/check bs=4096 skip=4294967297 count=1 2>/dev/null | dd bs=1 skip=31 2>/dev/null)" = HIGH
umount /mnt
echo DONE
