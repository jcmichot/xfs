#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Actual rsync, in isolated guests, with a Linux-populated large directory.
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
    sed "/^add('init', init.encode())/i add('directories', Path('directories-linux').read_bytes())\nadd('verify-rsync', Path('verify-rsync-linux').read_bytes())\nadd('rename_test', Path('rename-linux').read_bytes())\nadd('move-v4', Path('move-v4-linux').read_bytes())" "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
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
    capacity=$1; shift
    test ! -e "$image"
    truncate -s "$capacity" "$image"
    mkfs.xfs -K "$@" "$image" > "$image.mkfs" 2>&1
    linux_guest "$image-seed" '' rw,nouuid '/directories seed' EXTEND_OK
    offline "$image-seed"
    xfs_db -r -f -c 'sb 0' -c 'p dblocks agblocks agcount icount ifree' \
        -c 'path /large' -c 'p core.format core.nextents core.forkoff' \
        "$image" > "$image-seed.geometry"
    ;;
write)
    version=$1; log=$2; mount_options=$3; entries=${4:-0}
    rename_command="/rename_test run"
    if [[ ${5:-fresh} = prepared ]]; then rename_command=:; fi
    move_command=:; move_read=: 
    if [[ $entries != 0 ]]; then move_command="/move-v4 write $entries"; move_read="/move-v4 read $entries"; fi
    sys=$D/vm$version; build=$WORK/window-$version
    mkdir -p "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue:/usr/bin
kldload /xfs.ko
mount -t xfs -o $mount_options /dev/vtbd0 /mnt
mount -t tmpfs tmpfs /tmp
$rename_command
$move_command
/bin/sh /rsync-test
umount /tmp
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/verify-rsync updated
$move_read
/rename_test read-fragmented
umount /mnt
echo DONE_RSYNC
GUEST
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        rsync-test="$ROOT/tests/dev14.4/rsync.sh" usr/bin/rsync="$RSYNC_BUILD/$version/rsync"
        verify-rsync="$build/verify-rsync" rename_test="$build/rename_test"
        move-v4="$build/move-v4")
    for f in sh cat ls dd pax chmod rm mkdir; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in stat touch readlink awk; do grafts+=("usr/bin/$f=$sys/usr/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    for f in pwd.db spwd.db nsswitch.conf; do
        if [[ -f "$sys/etc/$f" ]]; then grafts+=("etc/$f=$sys/etc/$f"); fi
    done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log" ''
    rm -rf "$log.iso" "$log.iso-root"
    grep '^DONE_RSYNC' "$log.txt"
    offline "$log"
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.counters"
    # Preserve the final directory fork geometry as well as payload checks.
    for copy in av avH; do
        xfs_db -r -f -c "path /large/rsync-copy/$copy/large" \
            -c 'p core.format core.nextents core.size core.nblocks' -c bmap \
            "$image" > "$log-$copy.map"
    done
    ;;
read|linux-rw)
    log=$1; entries=${2:-0}
    move_read=:; if [[ $entries != 0 ]]; then move_read="/move-v4 read $entries"; fi
    if [[ $operation = read ]]; then
        linux_guest "$log" ',readonly=on' ro,nouuid,norecovery "/verify-rsync updated
$move_read
/rename_test read-fragmented" RSYNC_CONTENTS_OK
    else
        linux_guest "$log" '' rw,nouuid "/verify-rsync updated
$move_read
/rename_test read-fragmented
echo linux > /mnt/large/rsync-copy/linux-write
test \"\$(cat /mnt/large/rsync-copy/linux-write)\" = linux
rm /mnt/large/rsync-copy/linux-write" RSYNC_CONTENTS_OK
        offline "$log"
        xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.counters"
    fi
    ;;
*) exit 2 ;;
esac
