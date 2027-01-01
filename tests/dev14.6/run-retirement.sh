#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Complete V5 BMAP retirement. All writes are in isolated guests.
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
    sed "/^add('init', init.encode())/i add('dev146', Path('dev146-linux').read_bytes())" "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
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
# Some hosts require 4 KiB O_DIRECT alignment on their workspace.
# Use an exact sparse copy on a filesystem that supports xfsprogs' 512-byte
# metadata reads. The copy is private and never used by a running guest.
offline_dir=
trap 'if [[ -n $offline_dir ]]; then rm -rf "$offline_dir"; fi' EXIT
offline() {
    if [[ -n $offline_dir ]]; then rm -rf "$offline_dir"; fi
    offline_dir=$(mktemp -d "${XFS_OFFLINE_TMPDIR:-/tmp}/xfs-dev146-check.XXXXXXXX")
    offline_image=$offline_dir/disk.img
    cp --sparse=always "$image" "$offline_image"
    cmp -s "$image" "$offline_image"
    xfs_repair -n -m 1000 -f "$offline_image" > "$1.repair" 2>&1
    echo "DEBIAN_REPAIR_PASS $1"
}

case "$operation" in
seed)
    test ! -e "$image"
    truncate -s 536870912 "$image"
    mkfs.xfs -K -m crc=1,rmapbt=1,reflink=0 -i size=512 \
        -l size=64m -d agcount=4 "$image" > "$image.mkfs" 2>&1
    linux_guest "$image-seed" '' rw,nouuid "/dev146 seed" SEED_RETIREMENT_OK
    offline "$image-seed"
    xfs_db -r -f -c 'sb 0' -c 'p dblocks agblocks agcount icount ifree fdblocks' \
        "$offline_image" > "$image-seed.geometry"
    for target in /a/fragmented /b/replacement /a/single-leaf /a/multi-leaf /b/replace-file /b/hardlinks; do
        printf '\n%s\n' "$target" >> "$image-seed.geometry"
        xfs_db -r -f -c "path $target" \
            -c 'p core.format core.nextents core.size core.nblocks core.forkoff' -c bmap \
            "$offline_image" >> "$image-seed.geometry"
    done
    ;;
write|empty|finish)
    version=$1; log=$2
    sys=$D/vm$version; build=$WORK/window-$version
    mkdir -p "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    cat > "$log.sh" <<'GUEST'
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue:/usr/bin
kldload /xfs.ko
mount -t xfs -o rw /dev/vtbd0 /mnt
if [ "$PHASE" != finish ]; then
/dev146 files
/dev146 nonempty
mount -t tmpfs tmpfs /tmp
mkdir /tmp/empty
for dir in /mnt/a/fragmented /mnt/b/replacement; do
    rsync -av --delete /tmp/empty/ "$dir/"
    test -z "$(rsync -ani --checksum --delete /tmp/empty/ "$dir/")"
done
umount /tmp
echo BMAP_RSYNC_DELETE_OK
fi
if [ "$PHASE" = empty ]; then
    umount /mnt
    echo DONE_DEV146
    exit 0
fi
/dev146 directories
# Full archive copies and an incremental update after the freed blocks
# become reusable. Check real upstream rsync with links and permissions.
mount -t tmpfs tmpfs /tmp
mkdir /tmp/tree /tmp/tree/sub
printf 'first\n' > /tmp/tree/file
chmod 640 /tmp/tree/file
ln /tmp/tree/file /tmp/tree/sub/hard
ln -s ../file /tmp/tree/sub/sym
rsync -av /tmp/tree/ /mnt/a/copied/
rsync -avH /tmp/tree/ /mnt/a/copied/
test -z "$(rsync -aniH --checksum /tmp/tree/ /mnt/a/copied/)"
test "$(stat -f %i /mnt/a/copied/file)" = "$(stat -f %i /mnt/a/copied/sub/hard)"
printf 'changed\n' > /tmp/tree/file
rsync -avH --delete /tmp/tree/ /mnt/a/copied/
test -z "$(rsync -aniH --checksum --delete /tmp/tree/ /mnt/a/copied/)"
test "$(cat /mnt/a/copied/sub/sym)" = changed
umount /tmp
echo BMAP_RSYNC_COPY_UPDATE_OK
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/dev146 verify
umount /mnt
echo DONE_DEV146
GUEST
    sed -i "2i PHASE=$operation" "$log.sh"
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        usr/bin/rsync="$RSYNC_BUILD/$version/rsync" dev146="$build/dev146")
    for f in sh cat ls dd pax chmod rm mkdir rmdir ln; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in stat touch readlink awk; do grafts+=("usr/bin/$f=$sys/usr/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    for f in pwd.db spwd.db nsswitch.conf; do
        if [[ -f "$sys/etc/$f" ]]; then grafts+=("etc/$f=$sys/etc/$f"); fi
    done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log" ''
    rm -rf "$log.iso" "$log.iso-root"
    grep '^DONE_DEV146' "$log.txt"
    offline "$log"
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$offline_image" > "$log.counters"

    ;;
fault)
    version=$1; log=$2
    sys=$D/vm$version; build=$WORK/window-$version
    cd "$ROOT"
    output=$(KERNEL_SRC="$D/src$version/usr/src/sys" SYSROOT="$sys" \
        VNODE_HEADERS="$D/obj$version" bash tests/legacy/cross-build.sh "$version" fault)
    cd "$WORK"
    mkdir -p "$log.iso-root"/{dev,mnt,tmp}
    touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
    cat > "$log.sh" <<'GUEST'
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,stopcommit /dev/vtbd0 /mnt
/dev146 fault-file
umount /mnt
echo DONE_FAULT
GUEST
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev"
        mnt="$log.iso-root/mnt" tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc"
        etc/passwd="$sys/etc/passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$output/xfs.ko" dev146="$build/dev146")
    for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
    for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log-freebsd" ''
    rm -rf "$log.iso" "$log.iso-root"
    grep '^BMAP_COMMIT_STOP' "$log-freebsd.txt"
    grep '^DONE_FAULT' "$log-freebsd.txt"
    # Check that the Linux journal really contains pending metadata.
    offline_dir=$(mktemp -d "${XFS_OFFLINE_TMPDIR:-/tmp}/xfs-dev146-check.XXXXXXXX")
    cp --sparse=always "$image" "$offline_dir/disk.img"
    cmp -s "$image" "$offline_dir/disk.img"
    if xfs_repair -n -m 1000 -f "$offline_dir/disk.img" > "$log.dirty.repair" 2>&1; then
        echo "Expected dirty journal" >&2
        exit 1
    fi
    grep -q 'valuable metadata changes' "$log.dirty.repair"
    rm -rf "$offline_dir"
    offline_dir=
    linux_guest "$log-linux" '' rw,nouuid "/dev146 replay-file" BMAP_REPLAY_OK
    grep 'Starting recovery' "$log-linux.txt"
    offline "$log-clean"
    ;;

read|linux-rw)
    log=$1
    if [[ $operation == read ]]; then
        linux_guest "$log" ',readonly=on' ro,nouuid,norecovery "/dev146 verify" VERIFY_RETIREMENT_OK
    else
        linux_guest "$log" '' rw,nouuid "/dev146 verify
echo linux > /mnt/a/linux-write
test \"\$(cat /mnt/a/linux-write)\" = linux
rm /mnt/a/linux-write" VERIFY_RETIREMENT_OK
        offline "$log"
        xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$offline_image" > "$log.counters"
    fi
    ;;
*) exit 2 ;;
esac
