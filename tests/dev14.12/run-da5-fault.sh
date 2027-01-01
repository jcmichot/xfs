#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Linux-created wide DIR3 fixture. Never accepts anything but a regular
# disposable guest image in a private working directory.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
operation=$1; image=$2; shift 2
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
    local log=$1 command=$2 marker=$3 targets=${4:-}
    mkdir "$log"
    sed "/^add('init', init.encode())/i add('da', Path('da-linux').read_bytes())" \
        "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
    if [[ -n $targets ]]; then
        [[ $targets =~ ^[a-zA-Z0-9._-]+$ && -f $targets ]]
        cp "$targets" "$log/targets"
        sed -i "/^add('init', init.encode())/i add('targets', Path('$log/targets').read_bytes())" "$log/recovery_init.py"
    fi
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
    xfs_repair -n -m 1000 -f "$image" > "$1.repair" 2>&1
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$1.counters"
    python3 "$ROOT/tests/dev14.12/audit-da5.py" "$image" --path /wide > "$1.audit"
    echo "DA_REPAIR_PASS $1"
}
case "$operation" in
seed)
    test ! -e "$image"
    truncate -s 1073741824 "$image"
    mkfs.xfs -K -m crc=1,rmapbt=1,reflink=0 -i size=512 \
        -l size=64m -d agcount=4 "$image" > "$image.mkfs" 2>&1
    linux_guest "$image-seed" '/da seed' DA_SEED_OK
    offline "$image-seed"
    ;;
fault)
    version=$1; log=$2; targets=$3; all_targets=$4; join_option=${5:-stopjoin}
    case "$join_option" in stopjoin|stopjoinroot) ;; *) exit 2 ;; esac
    case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
    [[ $targets =~ ^[a-zA-Z0-9._-]+$ && -f $targets &&
       $all_targets =~ ^[a-zA-Z0-9._-]+$ && -f $all_targets ]]
    sys=$D/vm$version; build=$WORK/window-$version
    mkdir "$log.iso-root"
    mkdir "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    cat > "$log.sh" <<'GUEST'
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin
kldload /xfs.ko
mount -t xfs -o rw,JOIN_OPTION /dev/vtbd0 /mnt
/da cut-fault
umount /mnt
echo DA_GUEST_DONE
GUEST
    sed -i "s/JOIN_OPTION/$join_option/" "$log.sh"
    # The second binary uses a different read-only manifest location.
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        da="$build/da" da-verify="$build/da-verify" targets="$targets"
        all-targets="$all_targets")
    for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log"
    rm -rf "$log.iso" "$log.iso-root"
    grep '^DA_FAULT_UNLINK_OK' "$log.txt"
    grep 'xfs: stopping at directory join' "$log.txt"
    grep -E 'layout COMMIT durable, stopping before home writes|stopped after [0-9]+ directory home writes' "$log.txt"
    grep '^DA_GUEST_DONE' "$log.txt"
    # A nonzero repair result is expected BEFORE Linux log replay.
    set +e
    xfs_repair -n -m 1000 -f "$image" > "$log.dirty-repair" 2>&1
    status=$?
    set -e
    echo "$status" > "$log.dirty-status"
    test "$status" -ne 0
    grep -Ei 'valuable metadata changes|log.*replay|dirty log' "$log.dirty-repair"
    ;;
linux-prepare)
    log=$1; targets=$2
    linux_guest "$log" '/da cut' DA_CUT_OK "$targets"
    offline "$log"
    ;;
linux-cut)
    log=$1; targets=$2
    linux_guest "$log" '/da cut
/da verify' DA_VERIFY_OK "$targets"
    offline "$log"
    ;;
linux-rw)
    log=$1; targets=$2
    linux_guest "$log" '/da verify
echo linux > /mnt/linux-write
test "$(cat /mnt/linux-write)" = linux
rm /mnt/linux-write' DA_VERIFY_OK "$targets"
    offline "$log"
    ;;
*) exit 2 ;;
esac
