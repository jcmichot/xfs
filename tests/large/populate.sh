# Run inside the isolated Linux fixture guest only.
test -f /XFS_DISPOSABLE_GUEST || exit 99
for drive in vda vdb; do
    mount -t xfs -o rw,nouuid,nodev,nosuid /dev/$drive /mnt
    i=0
    while [ $i -lt 48 ]; do
        mkdir /mnt/d$i
        echo "group$i" >/mnt/d$i/data
        i=$((i+1))
    done
    mkdir /mnt/many
    for i in $(seq 1 800);do echo "$i" >/mnt/many/name$i;done
    ln -s many/name800 /mnt/link
    for i in $(seq 0 29); do
        printf 'bmap' | dd of=/mnt/sparse bs=4096 seek=$((2*i)) conv=notrunc 2>/dev/null
    done
    sync
    ls -i /mnt/d*/data
    umount /mnt
    echo READY-$drive
done
