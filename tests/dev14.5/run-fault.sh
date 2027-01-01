#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Separate fault-injection image; do NOT use the diagnostic module in
# production or substitute a real device. Uses upstream Linux recovery.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
operation=$1; version=$2
case "$operation" in
v4retire) options=rw,v4write; format=v4 ;;
v5move|v5replace|v5retire) options=rw; format=v5 ;;
v5dynamic) options=rw; format=seed ;;
*) exit 2 ;;
esac
prepare="/fault-dir prepare $operation"
interrupt="/fault-dir interrupt $operation"
replay="/fault-dir read $operation"
marker=NAMESPACE_COMMIT_STOP
recovered=NAMESPACE_REPLAY_OK
case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
log=fault-$operation-$version
image=$log.xfs
sys=$D/vm$version
test ! -e "$image" && test ! -L "$image"
if [[ $format == seed ]]; then
    # The caller supplies only the newly-created regular disposable V5 seed.
    : "${DYNAMIC_SEED:?Linux-created test seed}"
    test -f "$DYNAMIC_SEED" && test ! -L "$DYNAMIC_SEED"
    cp --sparse=always "$DYNAMIC_SEED" "$image"
    xfs_db -r -f -c 'agf 0' -c 'p rmaproot rmaplevel rmapblocks' "$image" > "$log.root"
    grep -q '^rmaproot = 7$' "$log.root"
else
    truncate -s 512M "$image"
fi
if [[ $format == v4 ]]; then
    mkfs.xfs -K -m crc=0 -i size=256,projid32bit=0 -n ftype=0 -l size=64m -d agcount=4 "$image" > "$log.mkfs" 2>&1
elif [[ $format == v5 ]]; then
    mkfs.xfs -K -m crc=1,rmapbt=1,reflink=0 -i size=512 -l size=64m -d agcount=4 "$image" > "$log.mkfs" 2>&1
fi
mkdir -p "$log.iso-root"/{dev,mnt,tmp}
setup='mkdir /mnt/short /mnt/leaf'
if [[ $format == seed ]]; then setup=:; fi
touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin:/rescue
kldload /xfs.ko
mount -t xfs -o $options /dev/vtbd0 /mnt
$setup
$prepare
umount /mnt
mount -t xfs -o $options,stopcommit /dev/vtbd0 /mnt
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
    xfs.ko="$(readlink -f xfs.ko)" fault-dir="$(readlink -f fault-dir)")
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
sed "/^add('init', init.encode())/i add('fault-dir', Path('fault-dir-linux').read_bytes())" \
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
xfs_db -r -f -c "sb 0" -c "p icount ifree fdblocks" "$image" > "$log.clean.counters"
echo "DEBIAN_REPAIR_PASS $log"
