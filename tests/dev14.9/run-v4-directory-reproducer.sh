#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Negative control: no orphan operations or fault injection at all.
# Retain the three selected names after 257 ordinary unlinks; run this
# on an isolated disposable image using either normal module.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable workspace}" "${D:?sysroots}"
cd "$WORK"
version=$1; label=$2; module=$3
case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
[[ $label =~ ^[a-zA-Z0-9._-]+$ && -f $module ]]
log=dir2-partial-$label-$version
image=$log.img
test ! -e "$image" && test ! -L "$image"
truncate -s 512M "$image"
mkfs.xfs -K -m crc=0 -i size=256,projid32bit=0 -n ftype=0 -l size=64m -d agcount=4 "$image" > "$log.mkfs" 2>&1
sys=$D/vm$version
clang-19 -target x86_64-unknown-freebsd$version --sysroot="$sys" -Wall -Wextra -Werror -O2 \
    -c "$ROOT/tests/dev14.9/retirement-fault-v4-directory-reproducer.c" -o "$log.o"
ld.lld-19 -o "$log.probe" --dynamic-linker /libexec/ld-elf.so.1 \
    "$sys/usr/lib/crt1.o" "$sys/usr/lib/crti.o" "$log.o" "$sys/lib/libc.so.7" \
    "$sys/usr/lib/libc_nonshared.a" "$sys/usr/lib/crtn.o"
mkdir -p "$log.iso-root"/{dev,mnt,tmp}
touch "$log.iso-root/XFS_DISPOSABLE_GUEST"
printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' > "$log.iso-root/rc"
cat > "$log.sh" <<'GUEST'
#!/bin/sh
set -eu
test -f /XFS_DISPOSABLE_GUEST
export PATH=/bin:/sbin
kldload /xfs.ko
mount -t xfs -o rw,v4write /dev/vtbd0 /mnt
/probe seed 19
umount /mnt
echo DIR2_PARTIAL_DONE
GUEST
grafts=(boot="$sys/boot" boot.config="$sys/boot.config" lib="$sys/lib"
    libexec="$sys/libexec" dev="$log.iso-root/dev" mnt="$log.iso-root/mnt"
    tmp="$log.iso-root/tmp" etc/rc="$log.iso-root/rc" etc/passwd="$sys/etc/passwd"
    etc/master.passwd="$sys/etc/master.passwd" etc/group="$sys/etc/group"
    XFS_DISPOSABLE_GUEST="$log.iso-root/XFS_DISPOSABLE_GUEST" test="$log.sh"
    xfs.ko="$module" probe="$log.probe")
for f in sh cat ls dd; do grafts+=("bin/$f=$sys/bin/$f"); done
for f in init kldload mount umount halt; do grafts+=("sbin/$f=$sys/sbin/$f"); done
genisoimage -quiet -R -b boot/cdboot -no-emul-boot -m firmware -graft-points -o "$log.iso" "${grafts[@]}"
timeout 600 qemu-system-x86_64 -accel tcg,tb-size=8 -vga none -display none -serial stdio \
    -m 256 -cpu max -nic none -no-reboot -drive "file=$image,if=virtio,format=raw" \
    -boot d -cdrom "$log.iso" > "$log.freebsd.raw" 2>&1
tr -d '\r' < "$log.freebsd.raw" > "$log.freebsd.txt"
grep '^DIR2_PARTIAL_DONE' "$log.freebsd.txt"
python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty | tee "$log.agi"
set +e
xfs_repair -n -m 640 -f "$image" > "$log.repair" 2>&1
status=$?
set -e
printf 'Repair exit status: %s\n' "$status" | tee "$log.status"
grep -E 'empty data block|bad tail|would rebuild directory' "$log.repair" || true
# Retain the textual evidence, not the image.
rm -- "$image" "$log.iso" "$log.o" "$log.probe"
rm -rf "$log.iso-root"
