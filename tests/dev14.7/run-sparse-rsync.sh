#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Real upstream rsync with an intentionally interrupted transfer.
# The data drive can only be an isolated, named, regular sparse image.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable work directory}" "${D:?sysroots}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}" "${RSYNC_BUILD:?upstream FreeBSD binaries}"
cd "$WORK"
operation=$1; image=$2; shift 2
[[ $image =~ ^[a-zA-Z0-9._-]+$ && ! -L $image ]]
guest() {
    local log=$1 mode=$2
    [[ -f $image && ! -L $image ]]
    timeout 1200 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none \
        -serial stdio -m 256 -cpu max -nic none -no-reboot \
        "${boot[@]}" -drive "file=$image,if=virtio,format=raw$mode" >"$log.raw" 2>&1
    tr -d '\r' <"$log.raw" >"$log.txt"
}
linux_guest() {
    local log=$1 mode=$2 options=$3 command=$4 marker=$5
    mkdir "$log"
    sed "/^add('init', init.encode())/i add('sparse-rsync', Path('sparse-rsync-linux').read_bytes())" \
        "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
    {
        sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
        echo 'touch /XFS_DISPOSABLE_GUEST'
        echo "mount -t xfs -o $options,nodev,nosuid /dev/vda /mnt"
        echo "$command"
        echo 'umount /mnt'
        echo 'echo LINUX_DONE'
        printf 'trap - EXIT\npoweroff -f\n'
    } > "$log/recovery_init.sh"
    python3 "$log/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log/init.cpio"
    boot=(-kernel "$LINUX_KERNEL" -initrd "$log/init.cpio" -append 'console=ttyS0 panic=1')
    guest "$log" "$mode"
    grep "^$marker" "$log.txt"
    grep '^LINUX_DONE' "$log.txt"
    rm -rf "$log"
}
offline() {
    local log=$1
    [[ -f $image && ! -L $image ]]
    xfs_repair -n -m 2800 -f "$image" > "$log.repair" 2>&1
    xfs_db -r -f -c 'sb 0' -c 'p dblocks agblocks agcount icount ifree fdblocks' \
        "$image" > "$log.counters"
    printf 'DEBIAN_REPAIR_PASS %s\n' "$log"
}
case "$operation" in
seed)
    profile=$1
    test ! -e "$image"
    case "$profile" in
        20tb)
            truncate -s 19999995985920 "$image"
            mkfs.xfs -K -m crc=0 -i size=256,projid32bit=0 -n ftype=0 \
                -l size=64m -d agsize=268435455b "$image" > "$image.mkfs" 2>&1 ;;
        20tib)
            truncate -s 21990232555520 "$image"
            mkfs.xfs -K -m crc=0 -i size=512,projid32bit=0 -n ftype=1 \
                -l size=64m -d agsize=167772160b "$image" > "$image.mkfs" 2>&1 ;;
        v5)
            truncate -s 536870912 "$image"
            mkfs.xfs -K -m crc=1,rmapbt=1,reflink=0 -i size=512 \
                -l size=64m -d agcount=4 "$image" > "$image.mkfs" 2>&1 ;;
        *) exit 2 ;;
    esac
    linux_guest "$image-seed" '' rw,nouuid 'printf "Debian seed\n" > /mnt/linux-created
echo DEBIAN_SEED_OK' DEBIAN_SEED_OK
    offline "$image-seed"
    ;;
interrupt|resume)
    version=$1; log=$2; profile=$3
    options=rw
    [[ $profile == v5 ]] || options=rw,v4write
    sys=$D/vm$version; build=$WORK/window-$version
    mkdir -p "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    {
        cat <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue:/usr/bin
kldload /xfs.ko
mount -t xfs -o $options /dev/vtbd0 /mnt
test "\$(cat /mnt/linux-created)" = "Debian seed"
mount -t tmpfs tmpfs /tmp
/sparse-rsync source /tmp/tree
rsync --version
GUEST
        if [[ $operation == interrupt ]]; then
            cat <<'GUEST'
mkdir /mnt/sync
# Rate-limit only to obtain a deterministic cancellation point. This
# is not a throughput or performance measurement.
rsync -avS --partial --bwlimit=128 --outbuf=L \
    /tmp/tree/00-resume.dat /mnt/sync/ >/tmp/transfer.log 2>&1 &
sender=$!
started=0
# Wait for the sender's line-buffered file announcement. The destination
# vnode may not expose an up-to-date size while rsync is writing it;
# require the independently verified partial length after cancellation.
for attempt in $(jot 60); do
    kill -0 "$sender" 2>/dev/null || break
    while IFS= read -r line; do
        if [ "$line" = 00-resume.dat ]; then
            started=1
            break
        fi
    done </tmp/transfer.log
    [ "$started" = 0 ] || break
    sleep 1
done
if [ "$started" = 0 ]; then
    kill -TERM "$sender" 2>/dev/null || :
    wait "$sender" || :
    cat /tmp/transfer.log
    echo "NO_TRANSFER_ANNOUNCEMENT"
    exit 1
fi
sleep 5
kill -TERM "$sender"
result=0
wait "$sender" || result=$?
cat /tmp/transfer.log
case "$result" in 19|20) ;; *) echo "Unexpected rsync cancellation status $result"; exit 1;; esac
sleep 1
/sparse-rsync partial /mnt/sync
umount /tmp
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/sparse-rsync partial /mnt/sync
umount /mnt
echo RSYNC_INTERRUPT_PERSIST_OK
GUEST
        else
            cat <<'GUEST'
/sparse-rsync partial /mnt/sync
rsync -avS --partial --no-whole-file /tmp/tree/ /mnt/sync/
/sparse-rsync initial /mnt/sync
test -z "$(rsync -anic --delete /tmp/tree/ /mnt/sync/)"
echo RSYNC_RESUME_OK
/sparse-rsync update-source /tmp/tree
rsync -avS --no-whole-file --delete /tmp/tree/ /mnt/sync/
/sparse-rsync updated /mnt/sync
test -z "$(rsync -anic --delete /tmp/tree/ /mnt/sync/)"
echo RSYNC_INCREMENTAL_OK
umount /tmp
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/sparse-rsync updated /mnt/sync
umount /mnt
echo RSYNC_SPARSE_FINAL_OK
GUEST
        fi
    } > "$log.sh"
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        usr/bin/rsync="$RSYNC_BUILD/$version/rsync" sparse-rsync="$build/sparse-rsync")
    for f in sh cat ls dd chmod rm mkdir sleep; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in stat touch readlink awk jot; do grafts+=("usr/bin/$f=$sys/usr/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    for f in pwd.db spwd.db nsswitch.conf; do
        if [[ -f "$sys/etc/$f" ]]; then grafts+=("etc/$f=$sys/etc/$f"); fi
    done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log" ''
    rm -rf "$log.iso" "$log.iso-root"
    if [[ $operation == interrupt ]]; then
        grep '^RSYNC_INTERRUPT_PERSIST_OK' "$log.txt"
    else
        grep '^RSYNC_SPARSE_FINAL_OK' "$log.txt"
        # xfs_db paths are filesystem-relative, without the guest mount point.
        xfs_db -r -f -c 'path /sync/01-sparse.dat' -c 'p core.size core.nblocks core.nextents' -c bmap \
            "$image" > "$log-sparse.map"
    fi
    offline "$log"
    ;;
read|linux-rw)
    log=$1
    if [[ $operation == read ]]; then
        linux_guest "$log" ',readonly=on' ro,nouuid,norecovery \
            '/sparse-rsync updated /mnt/sync' RSYNC_SPARSE_CONTENTS_OK
    else
        linux_guest "$log" '' rw,nouuid '/sparse-rsync updated /mnt/sync
printf "linux checked\n" > /mnt/sync/linux-check
test "$(cat /mnt/sync/linux-check)" = "linux checked"
rm /mnt/sync/linux-check' RSYNC_SPARSE_CONTENTS_OK
        offline "$log"
    fi
    ;;
*) exit 2;;
esac
