#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Actual rsync with an open replacement and an open --delete victim.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable work directory}" "${D:?sysroots}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}" "${RSYNC_BUILD:?upstream FreeBSD binaries}"
cd "$WORK"
profile=$1; version=$2
case "$version" in 14.5|15.2) ;; *) exit 2;; esac
case "$profile" in
    v4) format=(-m crc=0 -i size=256,projid32bit=0 -n ftype=0); options=rw,v4write ;;
    v5) format=(-m crc=1,rmapbt=1,reflink=0 -i size=512); options=rw ;;
    *) exit 2 ;;
esac
image=rsync-open-$profile-$version.img
log=rsync-open-$profile-$version
test ! -e "$image" && test ! -L "$image"
truncate -s 512M "$image"
mkfs.xfs -K "${format[@]}" -l size=64m -d agcount=4 "$image" > "$log.mkfs" 2>&1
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
mount -t xfs -o $options /dev/vtbd0 /mnt
mount -t tmpfs tmpfs /tmp
/usr/bin/rsync --version
/rsync-open exercise
umount /tmp
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/rsync-open verify
umount /mnt
echo RSYNC_OPEN_GUEST_DONE
GUEST
grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
    libexec="$sys/libexec" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
    tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
    etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
    XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
    test="$log.sh" xfs.ko="$(readlink -f "$build/xfs.ko")"
    rsync-open="$build/rsync-open" usr/bin/rsync="$RSYNC_BUILD/$version/rsync")
for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
for f in pwd.db spwd.db nsswitch.conf; do
    if [[ -f "$sys/etc/$f" ]]; then grafts+=("etc/$f=$sys/etc/$f"); fi
done
genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
# Image is a freshly created regular file in this directory. QEMU never
# sees any other writable drive; no host filesystem mount is used.
qemu=(timeout 600 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none
    -serial stdio -m 256 -cpu max -nic none -no-reboot -drive "file=$image,if=virtio,format=raw")
"${qemu[@]}" -boot d -cdrom "$log.iso" > "$log.freebsd.raw" 2>&1
tr -d '\r' < "$log.freebsd.raw" > "$log.freebsd.txt"
grep "^RSYNC_OPEN_POSIX_OK" "$log.freebsd.txt"
grep '^RSYNC_OPEN_GUEST_DONE' "$log.freebsd.txt"
rm -rf "$log.iso" "$log.iso-root"
python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.freebsd.agi"
xfs_repair -n -m 1000 -f "$image" > "$log.freebsd.repair" 2>&1
# Independently verify the persisted result on a Linux RW mount.
mkdir "$log.linux"
sed "/^add('init', init.encode())/i add('rsync-open', Path('rsync-open-linux').read_bytes())" \
    "$ROOT/tools/recovery_init.py" > "$log.linux/recovery_init.py"
{
    sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
    echo 'touch /XFS_DISPOSABLE_GUEST'
    echo 'mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt'
    echo '/rsync-open verify'
    echo 'umount /mnt'
    echo 'echo LINUX_DONE'
    printf 'trap - EXIT\npoweroff -f\n'
} > "$log.linux/recovery_init.sh"
python3 "$log.linux/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log.linux/init.cpio"
"${qemu[@]}" -kernel "$LINUX_KERNEL" -initrd "$log.linux/init.cpio" -append 'console=ttyS0 panic=1' > "$log.linux.raw" 2>&1
tr -d '\r' < "$log.linux.raw" > "$log.linux.txt"
grep '^RSYNC_OPEN_VERIFY_OK' "$log.linux.txt"
grep '^LINUX_DONE' "$log.linux.txt"
rm -rf "$log.linux"
python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.linux.agi"
xfs_repair -n -m 1000 -f "$image" > "$log.linux.repair" 2>&1
xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.linux.counters"
echo "DEBIAN_REPAIR_PASS $log actual FreeBSD rsync and Linux readback"
rm -- "$image"
