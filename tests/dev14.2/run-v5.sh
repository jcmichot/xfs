#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Run only in a private working directory; no host mounts or real devices.
# env.example in tests/v4trim/lab documents the prepared toolchain.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private working directory}" "${D:?FreeBSD sysroots}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
operation=$1; image=$2; shift 2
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
    sed "/^add('init', init.encode())/i add('verify', Path('v5-read-linux').read_bytes())" "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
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
format|write)
    version=$1; log=$2
    sys=$D/vm$version; build=$WORK/window-$version
    if [[ $operation = format ]]; then
        test ! -e "$image"
        # 20 TiB plus a short last allocation group.
        truncate -s 21990266109952 "$image"
        command="/newfs_xfs -D /dev/vtbd0"
    else
        test -f "$image"
        command="kldload /xfs.ko
mount -t xfs -o rw /dev/vtbd0 /mnt
/large-exercise
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/verify
umount /mnt"
    fi
    mkdir -p "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin
$command
echo DONE_V5
GUEST
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        newfs_xfs="$(readlink -f "$build/newfs_xfs")"
        large-exercise="$(readlink -f "$build/large-exercise")" verify="$build/v5-read")
    for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log" ''
    rm -rf "$log.iso" "$log.iso-root"
    grep '^DONE_V5' "$log.txt"
    offline "$log"
    if [[ $operation = write ]]; then
        grep '^V5_READ_PASS' "$log.txt"
        python3 "$ROOT/tests/large/mapcheck.py" "$image" > "$log.map"
        cat "$log.map"
    fi
    ;;
read)
    log=$1
    linux_guest "$log" ',readonly=on' ro,nouuid,norecovery "/verify" V5_READ_PASS
    ;;
*) exit 2 ;;
esac
