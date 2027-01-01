#!/bin/sh
# Replay an internal Linux XFS journal on an isolated copy only.
# Input must be an offline raw filesystem image, not a partition table.
set -eu
[ "$#" = 4 ] || { echo "usage: $0 image new-directory kernel initramfs" >&2; exit 2; }
[ -f "$1" ] && [ -f "$3" ] && [ -f "$4" ] || exit 2
kernel=$(realpath "$3")
initramfs=$(realpath "$4")
umask 077
mkdir -- "$2"
# Keep the original file out of the VM and never expose an existing output.
python3 - "$1" "$2/candidate.img" <<'PY'
import sys
with open(sys.argv[1], 'rb') as src, open(sys.argv[2], 'xb') as out:
    while block := src.read(1048576):
        if block.count(0) == len(block):
            out.seek(len(block), 1)
        else:
            out.write(block)
    out.truncate()
PY
cd -- "$2"
qemu-system-x86_64 -nodefaults -no-reboot -nic none -vga none \
    -display none -serial stdio -m 512 -cpu max -kernel "$kernel" \
    -initrd "$initramfs" -append 'console=ttyS0 panic=1' \
    -drive file=candidate.img,format=raw,if=virtio >console.txt 2>&1
tr -d '\r' <console.txt | grep -qx RECOVERY_UNMOUNTED
xfs_repair -n -m 256 -f candidate.img >repair.txt 2>&1
mv candidate.img recovered.img
echo 'Recovery guest unmounted the copy and the offline check passed.'
