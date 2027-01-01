#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Real rsync acceptance test for a DISPOSABLE FreeBSD XFS mount.
# No formatting, device writes, or changes outside two new test directories.
# Destination and source are retained for diagnosis.
set -eu
export LC_ALL=C
mountpoint=${1:-/xfs}
count=${COUNT:-800}
case "$count" in
    ''|*[!0-9]*) echo "COUNT must be an integer" >&2; exit 2 ;;
esac
test "$(id -u)" -eq 0 || { echo "Run as root" >&2; exit 2; }
command -v rsync >/dev/null || { echo "Install rsync first" >&2; exit 2; }
test "$(df -T "$mountpoint" | awk 'NR == 2 { print $2 }')" = xfs ||
    { echo "Not an XFS mount: $mountpoint" >&2; exit 2; }
source=$(mktemp -d /tmp/xfs-rsync-source.XXXXXX)
dest=$(mktemp -d "$mountpoint/.xfs-rsync-test.XXXXXX")
printf 'Source: %s\nDestination: %s\n' "$source" "$dest"

mkdir "$source/dir" "$source/large" "$dest/av" "$dest/avH"
printf 'initial payload\n' > "$source/file"
chmod 0640 "$source/file"
ln "$source/file" "$source/dir/hard"
ln -s ../file "$source/dir/relative"
ln -s /missing "$source/dangling"
long_target=$(awk 'BEGIN { for (i=0;i<1023;i++) printf "z" }')
ln -s "$long_target" "$source/long"
i=0
while [ "$i" -lt "$count" ]; do
    name=$(printf 'entry-%05d-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz' "$i")
    printf '%s\n' "$i" > "$source/large/$name"
    i=$((i + 1))
done

# -a includes symlinks, times, permissions, ownership and recursion.
# -H is additionally needed to preserve hard-link groups.
rsync -av "$source/" "$dest/av/"
rsync -avH "$source/" "$dest/avH/"
test "$(readlink "$dest/av/dir/relative")" = ../file
test "$(readlink "$dest/avH/dangling")" = /missing
test "$(readlink "$dest/avH/long")" = "$long_target"
test "$(stat -f %i "$dest/avH/file")" = "$(stat -f %i "$dest/avH/dir/hard")"
test "$(stat -f %l "$dest/avH/file")" = 2

# Second pass: default temporary-file replacement, changed symlink,
# and changed contents of the source hard-link group.
printf 'updated payload with a different size\n' > "$source/file"
rm "$source/dangling"
ln -s /other-missing "$source/dangling"
rsync -avH "$source/" "$dest/avH/"
test "$(cat "$dest/avH/file")" = "$(cat "$source/file")"
test "$(stat -f %i "$dest/avH/file")" = "$(stat -f %i "$dest/avH/dir/hard")"
test "$(readlink "$dest/avH/dangling")" = /other-missing
changes=$(rsync -aHni --checksum "$source/" "$dest/avH/")
if [ -n "$changes" ]; then
    printf 'Unexpected differences:\n%s\n' "$changes" >&2
    exit 1
fi
echo "RSYNC_OK; test directories retained for inspection."
