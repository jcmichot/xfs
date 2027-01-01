#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# The final unlink must join two leaves, join their internal parents,
# and contract the fixed root from two levels to one.
# Diagnostic code is used for one guest boot only.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}" "${D:?}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
version=$1; seed=$2; targets=$3; selection=$4; all_targets=$5
case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
for file in "$seed" "$targets" "$selection" "$all_targets"; do
    [[ $file =~ ^[a-zA-Z0-9._-]+$ && -f $file && ! -L $file ]]
done
log=recursive-fault-$version
image=$log.img
test ! -e "$image"
cp --sparse=always "$seed" "$image"
sys=$D/vm$version; build=$WORK/window-$version; fault=$WORK/fault-$version
guest() {
    local phase=$1; shift
    [[ -f $image && ! -L $image ]]
    timeout 900 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none \
        -serial stdio -m 256 -cpu max -nic none -no-reboot \
        "$@" -drive "file=$image,if=virtio,format=raw" > "$log.$phase.raw" 2>&1
    tr -d '\r' < "$log.$phase.raw" > "$log.$phase.txt"
}
freebsd() {
    local phase=$1 module=$2
    mkdir -p "$log.$phase.iso-root"/{dev,mnt,tmp}
    touch "$log.$phase.iso-root/XFS_DISPOSABLE_GUEST"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.$phase.iso-root/rc"
    {
        printf '#!/bin/sh\nset -eu\ntest -f /XFS_DISPOSABLE_GUEST\nexport PATH=/bin:/sbin\n'
        echo 'kldload /xfs.ko'
        if [[ $phase == prepare ]]; then
            echo 'mount -t xfs -o rw,v4write /dev/vtbd0 /mnt'
            echo '/da-fault prepare'
            echo 'umount /mnt'
            echo 'mount -t xfs -o ro /dev/vtbd0 /mnt'
            echo '/da-fault verify-before'
        else
            echo 'mount -t xfs -o rw,v4write,stopcommit /dev/vtbd0 /mnt'
            echo '/da-fault fault'
        fi
        echo 'umount /mnt'
        echo 'echo DA_RECURSIVE_GUEST_DONE'
    } > "$log.$phase.sh"
    grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
        libexec="$sys/libexec" dev="$log.$phase.iso-root/dev" mnt="$log.$phase.iso-root/mnt"
        tmp="$log.$phase.iso-root/tmp" etc/rc="$log.$phase.iso-root/rc" etc/passwd="$sys/etc/passwd"
        etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
        XFS_DISPOSABLE_GUEST="$log.$phase.iso-root/XFS_DISPOSABLE_GUEST"
        test="$log.$phase.sh" xfs.ko="$(readlink -f "$module")"
        da-fault="$build/da-fault" fault-targets="$targets" all-targets="$all_targets")
    for file in sh cat ls dd; do grafts+=("bin/$file=$sys/bin/$file"); done
    for file in init kldload mount umount halt; do grafts+=("sbin/$file=$sys/sbin/$file"); done
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points \
        -o "$log.$phase.iso" "${grafts[@]}"
    guest "$phase" -boot d -cdrom "$log.$phase.iso"
    grep '^DA_RECURSIVE_GUEST_DONE' "$log.$phase.txt"
    rm -rf "$log.$phase.iso" "$log.$phase.iso-root"
}
audit() {
    python3 "$ROOT/tests/dev14.11/audit-da.py" "$image" --path /wide "${@:2}" > "$log.$1.audit"
}
counters() {
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.$1.counters"
}
audit initial
freebsd prepare "$build/xfs.ko"
grep '^DA_RECURSIVE_PREPARE_OK' "$log.prepare.txt"
audit before
grep -q 'DA_AUDIT depth=2 .*index_pages=386 ' "$log.before.audit"
xfs_repair -n -m 640 -f "$image" > "$log.before.repair" 2>&1
counters before
# The fault module must leave the home pages unchanged, but make the
# transaction durable. The Linux kernel must then replay all its edits.
freebsd fault "$fault/xfs.ko"
grep '^DA_RECURSIVE_COMMIT_STOP' "$log.fault.txt"
audit dirty
cmp "$log.before.audit" "$log.dirty.audit"
counters dirty
cmp "$log.before.counters" "$log.dirty.counters"
set +e
xfs_repair -n -m 640 -f "$image" > "$log.dirty.repair" 2>&1
status=$?
set -e
test "$status" -ne 0
grep -q 'valuable metadata changes' "$log.dirty.repair"
mkdir "$log.linux"
cp "$targets" "$log.linux/fault-targets"
cp "$all_targets" "$log.linux/all-targets"
sed -e "/^add('init', init.encode())/i add('da-fault', Path('da-fault-linux').read_bytes())" \
    -e "/^add('init', init.encode())/i add('fault-targets', Path('$log.linux/fault-targets').read_bytes())" \
    -e "/^add('init', init.encode())/i add('all-targets', Path('$log.linux/all-targets').read_bytes())" \
    "$ROOT/tools/recovery_init.py" > "$log.linux/recovery_init.py"
{
    sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
    echo 'touch /XFS_DISPOSABLE_GUEST'
    echo 'mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt'
    echo '/da-fault verify'
    echo 'echo linux > /mnt/linux-write'
    echo 'test "$(cat /mnt/linux-write)" = linux'
    echo 'rm /mnt/linux-write'
    echo 'umount /mnt'
    echo 'echo LINUX_DONE'
    printf 'trap - EXIT\npoweroff -f\n'
} > "$log.linux/recovery_init.sh"
python3 "$log.linux/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log.linux/init.cpio"
guest linux -kernel "$LINUX_KERNEL" -initrd "$log.linux/init.cpio" -append 'console=ttyS0 panic=1'
grep 'Starting recovery' "$log.linux.txt"
grep '^DA_RECURSIVE_REPLAY_OK' "$log.linux.txt"
grep '^LINUX_DONE' "$log.linux.txt"
rm -rf "$log.linux"
xfs_repair -n -m 640 -f "$image" > "$log.linux.repair" 2>&1
counters linux
audit linux --verify-recursive "$selection"
grep '^DA_RECURSIVE_VERIFIED' "$log.linux.audit"
python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty
rm "$image"
echo DA_RECURSIVE_FAULT_PASS
