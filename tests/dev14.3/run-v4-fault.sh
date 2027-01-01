#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Separate fault-injection image; do NOT use the diagnostic module in
# production or substitute a real device. Uses upstream Linux recovery.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
operation=$1; version=$2
case "$operation" in
rename) prepare='/rename_test fault-prepare'; interrupt='/rename_test fault-rename'; replay='/rename_test fault-read';
    marker=FAULT_COMMIT_RETURNED_EIO; recovered=FAULT_REPLAY_OK ;;
remote) prepare=':'; interrupt='/links_test fault-remote'; replay='/links_test remote-replay';
    marker=REMOTE_COMMIT_STOP; recovered=REMOTE_REPLAY_OK ;;
hardlink) prepare='/links_test fault-source'; interrupt='/links_test fault-hardlink'; replay='/links_test hardlink-replay';
    marker=HARDLINK_COMMIT_STOP; recovered=HARDLINK_REPLAY_OK ;;
*) exit 2 ;;
esac
case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
log=fault-$operation-$version
image=$log.xfs
sys=$D/vm$version
test ! -e "$image" && test ! -L "$image"
truncate -s 512M "$image"
mkfs.xfs -K -m crc=0 -i size=256,projid32bit=0 -n ftype=0 -l size=64m -d agcount=4 "$image" > "$log.mkfs" 2>&1
mkdir -p "$log.iso-root"/{dev,mnt,tmp}
touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o rw,v4write /dev/vtbd0 /mnt
mkdir /mnt/short /mnt/leaf
$prepare
umount /mnt
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd0 /mnt
$interrupt
umount /mnt
echo DONE_FAULT
GUEST
printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
    libexec="$sys/libexec" rescue="$sys/rescue" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
    tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
    etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
    XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST" test="$log.sh"
    xfs.ko="$(readlink -f xfs.ko)" links_test="$(readlink -f links_test)" rename_test="$(readlink -f rename_test)")
for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
qemu=(timeout 600 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none
    -serial stdio -m 256 -cpu max -nic none -no-reboot -drive "file=$image,if=virtio,format=raw")
"${qemu[@]}" -boot d -cdrom "$log.iso" > "$log.freebsd.raw" 2>&1
grep -a "$marker" "$log.freebsd.raw"
grep -a DONE_FAULT "$log.freebsd.raw"
rm -rf "$log.iso" "$log.iso-root"
set +e
xfs_repair -n -m 640 -f "$image" > "$log.dirty.repair" 2>&1
repair_status=$?
set -e
printf 'Dirty repair status: %s\n' "$repair_status"
test "$repair_status" -ne 0
grep -q "valuable metadata changes" "$log.dirty.repair"
# Replay only on the guest's sole virtual data disk.
mkdir "$log.linux"
sed "/^add('init', init.encode())/i add('links_test', Path('links-linux').read_bytes())\nadd('rename_test', Path('rename-linux').read_bytes())" \
    "$ROOT/tools/recovery_init.py" > "$log.linux/recovery_init.py"
{
    sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
    echo 'touch /XFS_DISPOSABLE_GUEST'
    echo 'mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt'
    echo "$replay"
    echo 'umount /mnt'
    echo 'echo LINUX_DONE'
    printf 'trap - EXIT\npoweroff -f\n'
} > "$log.linux/recovery_init.sh"
python3 "$log.linux/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log.linux/init.cpio"
"${qemu[@]}" -kernel "$LINUX_KERNEL" -initrd "$log.linux/init.cpio" -append 'console=ttyS0 panic=1' > "$log.linux.raw" 2>&1
grep -a "$recovered" "$log.linux.raw"
grep -a "Starting recovery" "$log.linux.raw"
grep -a LINUX_DONE "$log.linux.raw"
rm -rf "$log.linux"
xfs_repair -n -m 640 -f "$image" > "$log.clean.repair" 2>&1
echo "DEBIAN_REPAIR_PASS $log"
