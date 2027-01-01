#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Dense V5 Leaf1 shrink and reuse. All writes are in isolated guests.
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
    sed "/^add('init', init.encode())/i add('dev148', Path('dev148-linux').read_bytes())" "$ROOT/tools/recovery_init.py" > "$log/recovery_init.py"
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
    offline_dir=$(mktemp -d "${XFS_OFFLINE_TMPDIR:-/tmp}/xfs-dev148-check.XXXXXXXX")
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
    linux_guest "$image-seed" '' rw,nouuid "/dev148 seed" LEAF1_SEED
    offline "$image-seed"
    xfs_db -r -f -c 'sb 0' -c 'p dblocks agblocks agcount icount ifree fdblocks' \
        "$offline_image" > "$image-seed.geometry"
    for target in /a/leaf /b/leaf /a/singleton /b/singleton /a/node /b/node; do
        printf '\n%s\n' "$target" >> "$image-seed.geometry"
        xfs_db -r -f -c "path $target" \
            -c 'p core.format core.nextents core.size core.nblocks core.forkoff' -c bmap \
            -c 'dblock 8388608' -c p "$offline_image" | sed -n '/^core\./p; /^data offset/p; /magic =/p' >> "$image-seed.geometry"
    done
    for target in /a/singleton /b/singleton /a/node /b/node; do
        case "$target" in */node) db=24;; *) db=4;; esac
        printf '\nTail of %s (logical page %s)\n' "$target" "$db" >> "$image-seed.geometry"
        xfs_db -r -f -c "path $target" -c "dblock $db" -c p "$offline_image" | sed -n '/du\[.*\]\.name =/p' >> "$image-seed.geometry"
    done
    ;;
partial|empty|reuse)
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
case "$PHASE" in
partial)
/dev148 partial
/dev148 verify-partial
;;
empty)
mount -t tmpfs tmpfs /tmp
mkdir /tmp/empty
for dir in /mnt/a/leaf /mnt/b/leaf; do
    rsync -av --delete /tmp/empty/ "$dir/"
    test -z "$(rsync -ani --checksum --delete /tmp/empty/ "$dir/")"
done
umount /tmp
echo LEAF1_RSYNC_EMPTY_OK
;;
reuse)
mount -t tmpfs tmpfs /tmp
/dev148 make-tree
for dir in /mnt/a/leaf /mnt/b/leaf; do
    rsync -avH --delete /tmp/tree/ "$dir/"
    test -z "$(rsync -aniH --checksum --delete /tmp/tree/ "$dir/")"
done
umount /tmp
/dev148 verify-reuse
echo LEAF1_RSYNC_REUSE_OK
;;
esac
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
if [ "$PHASE" = partial ]; then /dev148 verify-partial; fi
if [ "$PHASE" = reuse ]; then /dev148 verify-reuse; fi
umount /mnt
echo DONE_DEV148
GUEST
    sed -i "2i PHASE=$operation" "$log.sh"
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
        tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
        usr/bin/rsync="$RSYNC_BUILD/$version/rsync" dev148="$build/dev148")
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
    grep '^DONE_DEV148' "$log.txt"
    offline "$log"
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$offline_image" > "$log.counters"
    for target in /a/leaf /b/leaf; do
        printf '\n%s\n' "$target" >> "$log.geometry"
        xfs_db -r -f -c "path $target" -c 'p core.format core.nextents core.size core.nblocks core.forkoff' -c bmap "$offline_image" >> "$log.geometry"
    done
    ;;
read|linux-rw)
    log=$1
    if [[ $operation == read ]]; then
        linux_guest "$log" ',readonly=on' ro,nouuid,norecovery "/dev148 verify-reuse" LEAF1_VERIFY_REUSE_OK
    else
        linux_guest "$log" '' rw,nouuid "/dev148 verify-reuse
echo linux > /mnt/a/linux-write
test \"\$(cat /mnt/a/linux-write)\" = linux
rm /mnt/a/linux-write" LEAF1_VERIFY_REUSE_OK
        offline "$log"
        xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$offline_image" > "$log.counters"
    fi
    ;;
*) exit 2 ;;
esac
