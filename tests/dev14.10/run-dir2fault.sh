#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Diagnostic-only COMMIT interruption on an independent Linux seed copy.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
version=$1; mode=$2; seed=$3
case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
case "$mode" in leaf|node) ;; *) exit 2 ;; esac
[[ -f $seed && ! -L $seed ]]
log=dir2-fault-$mode-$version
image=$log.img
test ! -e "$image"
cp --sparse=always "$seed" "$image"
target=/rename-$mode-a
sys=$D/vm$version; build=$WORK/window-$version; fault=$WORK/fault-$version
python3 "$ROOT/tests/dev14.10/audit-dir2.py" "$image" --path "$target" > "$log.before.audit"
mkdir -p "$log.iso-root"/{dev,mnt,tmp}
touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin
kldload /xfs.ko
mount -t xfs -o rw,v4write,stopcommit /dev/vtbd0 /mnt
/dir2fault fault $mode
umount /mnt
echo DIR2_FAULT_GUEST_DONE
GUEST
grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
    libexec="$sys/libexec" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
    tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
    etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
    XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
    test="$log.sh" xfs.ko="$(readlink -f "$fault/xfs.ko")" dir2fault="$build/dir2fault")
for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
qemu=(timeout 600 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none
    -serial stdio -m 256 -cpu max -nic none -no-reboot -drive "file=$image,if=virtio,format=raw")
"${qemu[@]}" -boot d -cdrom "$log.iso" > "$log.freebsd.raw" 2>&1
tr -d '\r' < "$log.freebsd.raw" > "$log.freebsd.txt"
grep '^DIR2_COMMIT_STOP' "$log.freebsd.txt"
grep '^DIR2_FAULT_GUEST_DONE' "$log.freebsd.txt"
rm -rf "$log.iso" "$log.iso-root"
python3 "$ROOT/tests/dev14.10/audit-dir2.py" "$image" --path "$target" > "$log.dirty.audit"
cmp "$log.before.audit" "$log.dirty.audit"
set +e
xfs_repair -n -m 640 -f "$image" > "$log.dirty.repair" 2>&1
status=$?
set -e
test "$status" -ne 0
grep -q 'valuable metadata changes' "$log.dirty.repair"
mkdir "$log.linux"
sed "/^add('init', init.encode())/i add('dir2fault', Path('dir2fault-linux').read_bytes())" \
    "$ROOT/tools/recovery_init.py" > "$log.linux/recovery_init.py"
{
    sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
    echo 'touch /XFS_DISPOSABLE_GUEST'
    echo 'mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt'
    echo "/dir2fault verify $mode"
    echo 'umount /mnt'
    echo 'echo LINUX_DONE'
    printf 'trap - EXIT\npoweroff -f\n'
} > "$log.linux/recovery_init.sh"
python3 "$log.linux/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log.linux/init.cpio"
"${qemu[@]}" -kernel "$LINUX_KERNEL" -initrd "$log.linux/init.cpio" \
    -append 'console=ttyS0 panic=1' > "$log.linux.raw" 2>&1
tr -d '\r' < "$log.linux.raw" > "$log.linux.txt"
grep 'Starting recovery' "$log.linux.txt"
grep '^DIR2_REPLAY_OK' "$log.linux.txt"
grep '^LINUX_DONE' "$log.linux.txt"
rm -rf "$log.linux"
xfs_repair -n -m 640 -f "$image" > "$log.linux.repair" 2>&1
python3 "$ROOT/tests/dev14.10/audit-dir2.py" "$image" --path "$target" > "$log.after.audit"
python3 - "$log.before.audit" "$log.after.audit" <<'PY'
import re, sys
def fields(path):
    line = open(path).readline()
    return {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", line)}
before, after = map(fields, sys.argv[1:])
assert after["data"] == before["data"] - 1
assert after["end"] == before["end"] - 1
assert after["blocks"] < before["blocks"]
print("DIR2_REPLAY_ALLOCATION_OK")
PY
python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty
rm "$image"
