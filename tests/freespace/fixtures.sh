#!/bin/sh
# Debian guest host. No block device arguments, no existing files.
set -eu
umask 077
dir=$(mktemp -d "${TMPDIR:-/tmp}/freespace.XXXXXXXX")
echo "Disposable fixtures in $dir"
cd "$dir"
truncate -s 20000000000000 dec
truncate -s 20T bin
mkfs.xfs -K -l size=64m -m crc=0 -n ftype=0 dec
mkfs.xfs -K -l size=64m -m crc=0 -n ftype=1 -d agcount=32 -i size=512 bin
