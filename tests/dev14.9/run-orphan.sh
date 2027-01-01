#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Fresh disposable images only. No host mounts or real disk devices.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable work directory}" "${D:?sysroots}" "${LINUX_MODULES:?}" "${LINUX_KERNEL:?}" "${BUSYBOX:?}"
cd "$WORK"
profile=$1; version=$2; mode=$3
case "$version" in 14.5|15.2) ;; *) exit 2;; esac
case "$profile" in
    v4) format=(-m crc=0 -i size=256,projid32bit=0 -n ftype=0); options=rw,v4write; shift=19 ;;
    v5) format=(-m crc=1,rmapbt=1,reflink=0 -i size=512); options=rw; shift=18 ;;
    20tb) options=rw,v4write; shift=32; final_ag=18 ;;
    20tib) options=rw,v4write; shift=31; final_ag=31 ;;
    *) exit 2 ;;
esac
case "$mode" in normal|dirty|commit|high|bmap) ;; *) exit 2 ;; esac
log=orphan-$profile-$version-$mode
image=$log.img
test ! -e "$image" && test ! -L "$image"
if [[ $mode == high || $mode == bmap ]]; then
    if [[ $mode == high ]]; then [[ $profile == 20tb || $profile == 20tib ]]; else [[ $profile == v5 ]]; fi
    : "${ORPHAN_SEED:?Linux-created disposable seed}"
    [[ -f $ORPHAN_SEED && ! -L $ORPHAN_SEED ]]
    cp --sparse=always "$ORPHAN_SEED" "$image"
else
    [[ $profile == v4 || $profile == v5 ]]
    truncate -s 512M "$image"
    mkfs.xfs -K "${format[@]}" -l size=64m -d agcount=4 "$image" > "$log.mkfs" 2>&1
fi
xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.initial.counters"
sys=$D/vm$version; build=$WORK/window-$version
module=$(readlink -f "$build/xfs.ko")
if [[ $mode == commit ]]; then module=$(readlink -f "$WORK/fault-$version/xfs.ko"); fi
mkdir -p "$log.iso-root"/{dev,mnt,tmp}
touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
case "$mode" in
bmap)
    command="/orphan bmap
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/orphan bmap-read
umount /mnt
echo ORPHAN_GUEST_DONE"
    ;;
high)
    command="/orphan high $final_ag $shift
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
/orphan high-read $final_ag $shift
umount /mnt
echo ORPHAN_GUEST_DONE"
    ;;
normal)
    command="/orphan normal $shift
umount /mnt
mount -t xfs -o ro /dev/vtbd0 /mnt
test ! -e /mnt/orphan-chain
test ! -e /mnt/orphan-mapped
test ! -e /mnt/orphan-a
test ! -e /mnt/orphan-b
umount /mnt
echo ORPHAN_GUEST_DONE"
    ;;
dirty)
    command="/orphan prepare
umount /mnt
mount -t xfs -o $options /dev/vtbd0 /mnt
/orphan dirty"
    ;;
commit)
    command="/orphan prepare
umount /mnt
mount -t xfs -o $options,stopcommit /dev/vtbd0 /mnt
/orphan commit
umount /mnt
echo ORPHAN_GUEST_DONE"
    ;;
esac
cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin
kldload /xfs.ko
mount -t xfs -o $options /dev/vtbd0 /mnt
$command
GUEST
grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
    libexec="$sys/libexec" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
    tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
    etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
    XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST"
    test="$log.sh" xfs.ko="$module" orphan="$build/orphan")
for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
# Every guest has exactly one writable virtual disk, with no network.
qemu=(qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none
    -serial stdio -m 256 -cpu max -nic none -no-reboot -drive "file=$image,if=virtio,format=raw")
if [[ $mode == dirty ]]; then
    "${qemu[@]}" -boot d -cdrom "$log.iso" > "$log.freebsd.raw" 2>&1 &
    guest_pid=$!
    trap 'kill "$guest_pid" 2>/dev/null || true' EXIT
    ready=0
    for attempt in $(seq 1 600); do
        if grep -aq ORPHAN_DIRTY_READY "$log.freebsd.raw"; then ready=1; break; fi
        kill -0 "$guest_pid" 2>/dev/null || break
        sleep 1
    done
    test "$ready" -eq 1
    # Power-loss simulation: terminate precisely this guest, not another VM.
    kill -KILL "$guest_pid"
    wait "$guest_pid" || true
    trap - EXIT
else
    timeout 600 "${qemu[@]}" -boot d -cdrom "$log.iso" > "$log.freebsd.raw" 2>&1
fi
tr -d '\r' < "$log.freebsd.raw" > "$log.freebsd.txt"
case "$mode" in
bmap)
    grep '^ORPHAN_LINUX_BMAP_RETIRED extents=64' "$log.freebsd.txt"
    grep '^ORPHAN_LINUX_BMAP_RETIRED extents=520' "$log.freebsd.txt"
    test "$(grep -c '^ORPHAN_LINUX_BMAP_OK' "$log.freebsd.txt")" -eq 2
    grep '^ORPHAN_GUEST_DONE' "$log.freebsd.txt"
    python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.freebsd.agi"
    xfs_repair -n -m 1000 -f "$image" > "$log.freebsd.repair" 2>&1
    linux_test="/orphan bmap-read"
    ;;
high)
    grep '^HIGH_ORPHAN' "$log.freebsd.txt"
    test "$(grep -c '^ORPHAN_HIGH_OK' "$log.freebsd.txt")" -eq 2
    grep '^ORPHAN_GUEST_DONE' "$log.freebsd.txt"
    python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.freebsd.agi"
    xfs_repair -n -m 2800 -f "$image" > "$log.freebsd.repair" 2>&1
    xfs_db -r -f -c "path /d$final_ag/orphan-high-marker" -c bmap "$image" > "$log.map"
    # The marker is allocated in the last AG, at a real physical offset
    # beyond 16 TiB, not only a large logical sparse offset.
    python3 - "$log.map" "$final_ag" "$profile" <<'PYMAP'
import re, sys
text = open(sys.argv[1]).read()
match = re.search(r'data offset 4294967296 startblock (\d+) \((\d+)/(\d+)\)', text)
assert match, text
group, block = map(int, match.groups()[1:])
nominal = {"20tb": 268435455, "20tib": 167772160}[sys.argv[3]]
physical = (group * nominal + block) * 4096
assert group == int(sys.argv[2]) and physical > 2**44
print(f"HIGH_PHYSICAL_OK AG={group} byte={physical}")
PYMAP
    linux_test="/orphan high-read $final_ag $shift"
    ;;
normal)
    for marker in ORPHAN_CHAIN_OK ORPHAN_MMAP_OK ORPHAN_CROSS_RENAME_OK ORPHAN_GUEST_DONE; do
        grep "^$marker" "$log.freebsd.txt"
    done
    python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.freebsd.agi"
    xfs_repair -n -m 640 -f "$image" > "$log.freebsd.repair" 2>&1
    linux_test="/orphan normal $shift"
    ;;
dirty)
    grep '^ORPHAN_DIRTY_READY' "$log.freebsd.txt"
    python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" dirty | tee "$log.dirty.agi"
    # Check that FreeBSD refuses the dirty orphan chain, without changing
    # a byte. Use the same image, not a hardware device.
    sha256sum "$image" > "$log.before-guard.sha"
    cat > "$log.sh" <<GUEST
#!/bin/sh
set -eu
export PATH=/bin:/sbin
kldload /xfs.ko
if mount -t xfs -o $options /dev/vtbd0 /mnt; then
    umount /mnt
    exit 1
fi
echo ORPHAN_RW_GUARD_OK
GUEST
    rm "$log.iso"
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
    timeout 600 "${qemu[@]}" -boot d -cdrom "$log.iso" > "$log.guard.raw" 2>&1
    grep -a ORPHAN_RW_GUARD_OK "$log.guard.raw"
    sha256sum -c "$log.before-guard.sha" | tee "$log.guard.txt"
    linux_test="/orphan recovered"
    ;;
commit)
    grep '^ORPHAN_COMMIT_STOP' "$log.freebsd.txt"
    grep '^ORPHAN_GUEST_DONE' "$log.freebsd.txt"
    python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.prehome.agi"
    linux_test="/orphan recovered"
    ;;
esac
if [[ $mode == dirty || $mode == commit ]]; then
    set +e
    xfs_repair -n -m 640 -f "$image" > "$log.dirty.repair" 2>&1
    repair_status=$?
    set -e
    printf 'Dirty repair status: %s\n' "$repair_status" | tee "$log.dirty.status"
    test "$repair_status" -ne 0
fi
rm -rf "$log.iso" "$log.iso-root"
mkdir "$log.linux"
sed "/^add('init', init.encode())/i add('orphan', Path('orphan-linux').read_bytes())" \
    "$ROOT/tools/recovery_init.py" > "$log.linux/recovery_init.py"
{
    sed '/^mount -t xfs/,$d' "$ROOT/tools/recovery_init.sh"
    echo 'touch /XFS_DISPOSABLE_GUEST'
    echo 'mount -t xfs -o rw,nouuid,nodev,nosuid /dev/vda /mnt'
    echo "$linux_test"
    echo 'umount /mnt'
    echo 'echo LINUX_DONE'
    printf 'trap - EXIT\npoweroff -f\n'
} > "$log.linux/recovery_init.sh"
python3 "$log.linux/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log.linux/init.cpio"
timeout 600 "${qemu[@]}" -kernel "$LINUX_KERNEL" -initrd "$log.linux/init.cpio" -append 'console=ttyS0 panic=1' > "$log.linux.raw" 2>&1
tr -d '\r' < "$log.linux.raw" > "$log.linux.txt"
grep '^LINUX_DONE' "$log.linux.txt"
if [[ $mode == bmap ]]; then
    grep '^ORPHAN_LINUX_BMAP_OK' "$log.linux.txt"
elif [[ $mode == high ]]; then
    grep '^ORPHAN_HIGH_OK' "$log.linux.txt"
elif [[ $mode == normal ]]; then
    for marker in ORPHAN_CHAIN_OK ORPHAN_MMAP_OK ORPHAN_CROSS_RENAME_OK; do
        grep "^$marker" "$log.linux.txt"
    done
else
    grep '^ORPHAN_RECOVERY_OK' "$log.linux.txt"
    grep -a 'Starting recovery' "$log.linux.txt"
fi
rm -rf "$log.linux"
python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.linux.agi"
xfs_repair -n -m 2800 -f "$image" > "$log.linux.repair" 2>&1
xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.linux.counters"
python3 - "$log.initial.counters" "$log.linux.counters" "$mode" <<'PYCOUNTERS'
import sys
def used(path):
    counters = dict(line.strip().split(" = ") for line in open(path))
    return int(counters["icount"]) - int(counters["ifree"])
before, after = used(sys.argv[1]), used(sys.argv[2])
expected = {"normal": 0, "bmap": -2}.get(sys.argv[3], 1)
assert after - before == expected, (before, after, expected)
print(f"INODE_COUNT_OK before={before} after={after}")
PYCOUNTERS
echo "DEBIAN_REPAIR_PASS $log"
rm -- "$image"
