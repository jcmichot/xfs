#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
phase=$1; image=$2; shift 2
[[ $image =~ ^[a-zA-Z0-9._-]+$ && ! -L $image ]]
guest() {
    local log=$1
    [[ -f $image && ! -L $image ]]
    timeout 1200 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none \
        -serial stdio -m 256 -cpu max -nic none -no-reboot \
        "${boot[@]}" -drive "file=$image,if=virtio,format=raw" > "$log.raw" 2>&1
    tr -d '\r' < "$log.raw" > "$log.txt"
}
linux_guest() {
    local log=$1 command=$2 marker=$3
    mkdir "$log"
    sed "/^add('init', init.encode())/i add('shrink', Path('shrink-linux').read_bytes())" \
        "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
    {
        sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
        echo 'touch /XFS_DISPOSABLE_GUEST'
        echo 'mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt'
        echo "$command"
        echo 'umount /mnt'
        echo 'echo LINUX_DONE'
        printf 'trap - EXIT\npoweroff -f\n'
    } > "$log/recovery_init.sh"
    python3 "$log/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log/init.cpio"
    boot=(-kernel "$LINUX_KERNEL" -initrd "$log/init.cpio" -append 'console=ttyS0 panic=1')
    guest "$log"
    grep "^$marker" "$log.txt"
    grep '^LINUX_DONE' "$log.txt"
    rm -rf "$log"
}
offline() {
    local log=$1
    # Large sparse volumes need more than the default 1 GiB repair cap.
    # Serialize the independent offline checks to keep host RAM bounded.
    flock "$WORK/.repair.lock" xfs_repair -n -m 2800 -f "$image" > "$log.repair" 2>&1
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' -c 'path /shrink' \
        -c 'p core.format core.nextents core.size core.nblocks core.forkoff' -c bmap "$image" > "$log.geometry"
    echo "SHRINK_REPAIR_PASS $log"
}
case "$phase" in
repair-only)
    offline "$1"
    ;;
seed)
    profile=$1
    test ! -e "$image"
    case "$profile" in
        v4-256) bytes=536870912; geometry=(-m crc=0 -i size=256,projid32bit=0 -n ftype=0 -d agcount=4);;
        v4-512) bytes=536870912; geometry=(-m crc=0 -i size=512 -n ftype=1 -d agcount=4);;
        20tb) bytes=19999995985920; geometry=(-m crc=0 -i size=256,projid32bit=0 -n ftype=0 -d agsize=268435455b);;
        20tib) bytes=21990232555520; geometry=(-m crc=0 -i size=512,projid32bit=0 -n ftype=1 -d agsize=167772160b);;
        *) exit 2;;
    esac
    truncate -s "$bytes" "$image"
    mkfs.xfs -K "${geometry[@]}" -l size=64m "$image" > "$image.mkfs" 2>&1
    linux_guest "$image-seed" '/shrink seed' 'SHRINK_PHASE_OK seed'
    offline "$image-seed"
    ;;
block|local|grow|empty)
    version=$1; log=$2
    case "$version" in 14.5|15.2) ;; *) exit 2;; esac
    sys=$D/vm$version; build=$WORK/window-$version
    mkdir -p "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin
kldload /xfs.ko
mount -t xfs -o rw,v4write /dev/vtbd0 /mnt
/shrink $phase
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/shrink verify-$phase
umount /mnt
echo SHRINK_GUEST_DONE
GUEST
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")" shrink="$build/shrink")
    for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log"
    rm -rf "$log.iso" "$log.iso-root"
    grep "^SHRINK_PHASE_OK $phase" "$log.txt"
    grep "^SHRINK_PHASE_OK verify-$phase" "$log.txt"
    grep '^SHRINK_GUEST_DONE' "$log.txt"
    offline "$log"
    ;;
linux-rw)
    log=$1; verify=$2
    [[ $verify =~ ^(block|local|grow|empty)$ ]]
    linux_guest "$log" "/shrink verify-$verify
echo linux > /mnt/linux-write
test \"\$(cat /mnt/linux-write)\" = linux
rm /mnt/linux-write" "SHRINK_PHASE_OK verify-$verify"
    offline "$log"
    ;;
*) exit 2;;
esac
