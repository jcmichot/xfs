#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Real rsync creates and removes indexed directories across allocation groups.
set -eu
test -f /XFS_DISPOSABLE_GUEST
mount -t tmpfs tmpfs /tmp
mkdir /tmp/empty /tmp/tree /tmp/tree/block /tmp/tree/leaf /tmp/tree/node
for shape in block leaf node; do
    case "$shape" in block) count=10;; leaf) count=100;; node) count=600;; esac
    index=0
    while [ "$index" -lt "$count" ]; do
        name=$(printf 'entry-%05d-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz' "$index")
        printf '%s\n' "$index" > "/tmp/tree/$shape/$name"
        index=$((index + 1))
    done
done
mkdir /mnt/large/retire-freebsd
rsync --version
rsync -av /tmp/tree/ /mnt/large/retire-freebsd/
test -z "$(rsync -ani --checksum /tmp/tree/ /mnt/large/retire-freebsd/)"
echo V5_RSYNC_CREATE_OK
# An optional independent regression empties the indexed node in place,
# then inserts into the same DA leaf tree before removing the directories.
# This exercises reuse of stale LeafN slots instead of only final retirement.
if [ "${XFS_RSYNC_REUSE:-0}" = 1 ]; then
    rsync -av --delete /tmp/empty/ /mnt/large/retire-freebsd/node/
    test -z "$(rsync -ani --checksum --delete /tmp/empty/ /mnt/large/retire-freebsd/node/)"
    rsync -av /tmp/tree/node/ /mnt/large/retire-freebsd/node/
    test -z "$(rsync -ani --checksum /tmp/tree/node/ /mnt/large/retire-freebsd/node/)"
    echo V5_RSYNC_STALE_REUSE_OK
fi
# First delete the Linux-created tree, then the one allocated via XFS FreeBSD.
for tree in retire-linux retire-freebsd; do
    rsync -av --delete /tmp/empty/ "/mnt/large/$tree/"
    test -z "$(rsync -ani --checksum --delete /tmp/empty/ "/mnt/large/$tree/")"
    rmdir "/mnt/large/$tree"
    echo "V5_RSYNC_DELETE_OK $tree"
done
umount /tmp
