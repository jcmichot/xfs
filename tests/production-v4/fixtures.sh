#!/bin/sh
# Debian 13 laboratory only: create a NEW regular sparse image, never a device.
# Requires roughly 2 GiB of physical storage for the initialized journal.
set -eu
umask 077
work=$(mktemp -d "${TMPDIR:-/tmp}/xfs-production-v4.XXXXXXXX")
cd "$work"
truncate -s 19999995985920 exact
mkfs.xfs -K -m crc=0 -i size=256,projid32bit=0 -n ftype=0 \
    -l size=2038m -d agsize=268435455b exact > exact.mkfs 2>&1
xfs_db -r -f -c 'sb 0' \
    -c 'p dblocks agblocks agcount features2 logstart logblocks logsunit agblklog inopblog' \
    exact > exact.geometry
grep -qx 'dblocks = 4882811520' exact.geometry
grep -qx 'agblocks = 268435455' exact.geometry
grep -qx 'agcount = 19' exact.geometry
grep -qx 'features2 = 0xa' exact.geometry
grep -qx 'logstart = 2415919108' exact.geometry
grep -qx 'logblocks = 521728' exact.geometry
xfs_repair -n -m 2800 -f exact > exact.initial-repair 2>&1
printf 'Disposable regular file: %s/exact\n' "$work"
