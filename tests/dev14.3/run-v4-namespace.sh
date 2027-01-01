#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Run only in a private working directory; no host mounts or real devices.
# env.example in tests/v4trim/lab documents the prepared toolchain.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private working directory}" "${D:?FreeBSD sysroots}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
operation=$1; image=$2; group=$3; inode_shift=$4; shift 4
[[ $image =~ ^[a-zA-Z0-9._-]+$ && ! -L $image ]]
guest() {
    local log=$1 mode=$2
    [[ -f $image && ! -L $image ]]
    timeout 1200 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none \
        -serial stdio -m "${GUEST_RAM:-192}" -cpu max -nic none -no-reboot \
        "${boot[@]}" -drive "file=$image,if=virtio,format=raw$mode" >"$log.raw" 2>&1
    tr -d '\r' <"$log.raw" >"$log.txt"
}
linux_guest() {
    local log=$1 mode=$2 mount_options=$3 command=$4 marker=$5
    mkdir "$log"
    sed "/^add('init', init.encode())/i add('namespace', Path('namespace-linux').read_bytes())\nadd('rename_test', Path('rename-linux').read_bytes())" "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py" 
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


case $operation in
seed)
    capacity=$1; nominal=$2; inode_size=$3; ftype=$4
    test ! -e "$image"
    truncate -s "$capacity" "$image"
    mkfs.xfs -K -m crc=0 -i "size=$inode_size,projid32bit=0" -n "ftype=$ftype" \
        -l size=64m -d "agsize=${nominal}b" "$image" > "$image.mkfs" 2>&1
    linux_guest "$image-seed" '' rw,nouuid "/namespace seed $group $inode_shift
/rename_test seed-fragmented
/rename_test extend" EXTEND_OK
    offline "$image-seed"
    xfs_db -r -f -c 'sb 0' -c 'p dblocks agblocks agcount icount ifree' \
        -c 'path /large' -c 'p core.format core.nextents core.forkoff' \
        "$image" > "$image-seed.geometry"
    ;;
write)
    version=$1; log=$2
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
mount -t xfs -o rw,v4write /dev/vtbd0 /mnt
/namespace write $group $inode_shift
/rename_test run
mount -t tmpfs tmpfs /tmp
mkdir /tmp/fixture /mnt/archive
mkdir /tmp/fixture/sub
echo archive-copy > /tmp/fixture/source
ln /tmp/fixture/source /tmp/fixture/sub/alias
ln -s ../source /tmp/fixture/sub/relative
ln -s /missing /tmp/fixture/dangling
chmod 0640 /tmp/fixture/source
touch -t 202311142213 /tmp/fixture/source
(cd /tmp/fixture && pax -rw -pe . /mnt/archive)
test "\$(stat -f %i /mnt/archive/source)" = "\$(stat -f %i /mnt/archive/sub/alias)"
test "\$(stat -f %m /mnt/archive/source)" = "\$(stat -f %m /tmp/fixture/source)"
echo PAX_OK
umount /tmp
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/namespace read $group $inode_shift
/rename_test read-fragmented
umount /mnt
echo DONE_V4_NAMESPACE
GUEST
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        namespace="$build/namespace" rename_test="$build/rename_test")
    for f in sh cat ls dd pax; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in stat touch readlink; do grafts+=("usr/bin/$f=$sys/usr/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log" ''
    rm -rf "$log.iso" "$log.iso-root"
    grep '^DONE_V4_NAMESPACE' "$log.txt"
    offline "$log"
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' \
        -c "path /d$group/renamed-child/payload" -c 'bmap' "$image" > "$log.map"
    ;;
read|linux-rw)
    log=$1
    if [[ $operation = read ]]; then
        linux_guest "$log" ',readonly=on' ro,nouuid,norecovery             "/namespace read $group $inode_shift
/rename_test read-fragmented" ORIGINAL_CONTENTS_OK
    else
        linux_guest "$log" '' rw,nouuid "/namespace linux-rw $group $inode_shift
/rename_test read-fragmented" ORIGINAL_CONTENTS_OK
        offline "$log"
    fi
    ;;
*) exit 2 ;;
esac
