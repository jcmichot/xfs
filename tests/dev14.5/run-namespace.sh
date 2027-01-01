#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Indexed namespace retirement and moves. All writes are in isolated guests.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable workspace}" "${D:?sysroots}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}" "${RSYNC_BUILD:?upstream FreeBSD binaries}"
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
    local log=$1 mode=$2 mount_options=$3 command=$4 marker=$5
    mkdir "$log"
    sed "/^add('init', init.encode())/i add('dev145', Path('dev145-linux').read_bytes())" "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
    {
        sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
        echo 'touch /XFS_DISPOSABLE_GUEST'
        echo "mount -t xfs -o $mount_options,nodev,nosuid /dev/vda /mnt"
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
    xfs_repair -n -m 2800 -f "$image" > "$1.repair" 2>&1
    echo "DEBIAN_REPAIR_PASS $1"
}
case "$operation" in
seed)
    profile=$1
    test ! -e "$image"
    case "$profile" in
    20tb)
        truncate -s 19999995985920 "$image"
        mkfs.xfs -K -m crc=0 -i size=256,projid32bit=0 -n ftype=0 \
            -l size=64m -d agsize=268435455b "$image" > "$image.mkfs" 2>&1
        mode=v4 ;;
    20tib)
        truncate -s 21990232555520 "$image"
        mkfs.xfs -K -m crc=0 -i size=512,projid32bit=0 -n ftype=1 \
            -l size=64m -d agsize=167772160b "$image" > "$image.mkfs" 2>&1
        mode=v4 ;;
    v5|v5-retire)
        truncate -s 536870912 "$image"
        mkfs.xfs -K -m crc=1,rmapbt=1,reflink=0 -i size=512 \
            -l size=64m -d agcount=4 "$image" > "$image.mkfs" 2>&1
        mode=$profile ;;
    *) exit 2 ;;
    esac
    linux_guest "$image-seed" '' rw,nouuid "/dev145 seed-$mode" EXTEND_OK
    offline "$image-seed"
    xfs_db -r -f -c 'sb 0' -c 'p dblocks agblocks agcount icount ifree fdblocks' \
        "$image" > "$image-seed.geometry"
    if [[ $mode == v4 ]]; then
        paths=(/large/retire/block /large/retire/leaf /large/retire/node
            /large/retire/bmap /large/retire/bmap-file /large/replace-indexed
            /large/replace-bmap-file)
    elif [[ $mode == v5-retire ]]; then
        paths=(/block /leaf /node /large /large/retire-linux/block
            /large/retire-linux/leaf /large/retire-linux/node /large/replace-indexed)
    else
        paths=(/block /leaf /node /large)
    fi
    for target in "${paths[@]}"; do
        printf '\n%s\n' "$target" >> "$image-seed.geometry"
        xfs_db -r -f -c "path $target" \
            -c 'p core.format core.nextents core.size core.nblocks core.forkoff' -c bmap \
            "$image" >> "$image-seed.geometry"
    done
    ;;
write)
    version=$1; log=$2; mode=$3
    sys=$D/vm$version; build=$WORK/window-$version
    mkdir -p "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    if [[ $mode == v4 ]]; then
        options=rw,v4write
        commands='/dev145 nonempty
/dev145 replace-v4
mount -t tmpfs tmpfs /tmp
mkdir /tmp/empty
rsync --version
rsync -av --delete /tmp/empty/ /mnt/large/retire/
test -z "$(rsync -ani --checksum --delete /tmp/empty/ /mnt/large/retire/)"
rmdir /mnt/large/retire
umount /tmp
echo RSYNC_INDEXED_DELETE_OK'
    elif [[ $mode == v5-retire ]]; then
        options=rw
        commands='/dev145 replace-mapped-v5
/bin/sh /rsync-retire
/dev145 move-v5'
        if [[ ${XFS_RSYNC_REUSE:-0} == 1 ]]; then
            commands='/dev145 replace-mapped-v5
XFS_RSYNC_REUSE=1 /bin/sh /rsync-retire
/dev145 move-v5'
        fi
    else
        options=rw
        commands='/dev145 move-v5'
    fi
    cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue:/usr/bin
kldload /xfs.ko
mount -t xfs -o $options /dev/vtbd0 /mnt
$commands
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/dev145 verify-$mode
umount /mnt
echo DONE_DEV145
GUEST
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        usr/bin/rsync="$RSYNC_BUILD/$version/rsync" dev145="$build/dev145"
        rsync-retire="$ROOT/tests/dev14.5/rsync-retire.sh")
    for f in sh cat ls dd pax chmod rm mkdir rmdir; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in stat touch readlink awk; do grafts+=("usr/bin/$f=$sys/usr/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    for f in pwd.db spwd.db nsswitch.conf; do
        if [[ -f "$sys/etc/$f" ]]; then grafts+=("etc/$f=$sys/etc/$f"); fi
    done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log" ''
    rm -rf "$log.iso" "$log.iso-root"
    grep '^DONE_DEV145' "$log.txt"
    offline "$log"
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.counters"
    ;;
read|linux-rw)
    log=$1; mode=$2
    if [[ $mode == v4 ]]; then marker=V4_RETIRE_CONTENTS_OK; directory=/mnt/large
    elif [[ $mode == v5-retire ]]; then marker=V5_RETIRE_CONTENTS_OK; directory=/mnt/short/moved-large
    else marker=V5_MOVE_CONTENTS_OK; directory=/mnt/short/moved-large; fi
    if [[ $operation == read ]]; then
        linux_guest "$log" ',readonly=on' ro,nouuid,norecovery "/dev145 verify-$mode" "$marker"
    else
        linux_guest "$log" '' rw,nouuid "/dev145 verify-$mode
echo linux > $directory/linux-write
test \"\$(cat $directory/linux-write)\" = linux
rm $directory/linux-write" "$marker"
        offline "$log"
        xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.counters"
    fi
    ;;
*) exit 2 ;;
esac
