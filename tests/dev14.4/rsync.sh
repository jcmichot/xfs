#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Real upstream rsync in an isolated FreeBSD guest. The fixture and
# destination must not exist; preserve the destination for Linux verification.
set -eu
export LC_ALL=C TZ=UTC
test -f /XFS_DISPOSABLE_GUEST
source=/tmp/rsync-fixture
destination=/mnt/large/rsync-copy
test ! -e "$source" && test ! -e "$destination"
command -v rsync
rsync --version
mkdir "$source" "$destination"
mkdir "$source/dir" "$source/large" "$destination/av" "$destination/avH"
printf 'initial payload\n' > "$source/file"
chmod 0640 "$source/file"
chown 1234:2345 "$source/file"
touch -t 202311142213.20 "$source/file"
ln "$source/file" "$source/dir/hard"
ln -s ../file "$source/dir/relative"
ln -s /missing "$source/dangling"
long_target=$(awk 'BEGIN { for (i=0;i<1023;i++) printf "z" }')
ln -s "$long_target" "$source/long"
i=0
while [ "$i" -lt 800 ]; do
    name=$(printf 'entry-%05d-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz' "$i")
    printf '%s\n' "$i" > "$source/large/$name"
    i=$((i + 1))
done
# Default archive mode does not imply hard-link preservation.
rsync -av "$source/" "$destination/av/"
rsync -avH "$source/" "$destination/avH/"
/verify-rsync initial
printf 'updated payload with a different size\n' > "$source/file"
touch -t 202411142213.20 "$source/file"
rm "$source/dangling"
ln -s /other-missing "$source/dangling"
# Delete, update, replace and add in an indexed directory.
rm "$source/large/entry-00000-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz"
printf 'new entry\n' > "$source/large/new-entry"
rsync -avH --delete "$source/" "$destination/avH/"
/verify-rsync updated
changes=$(rsync -aHni --checksum --delete "$source/" "$destination/avH/")
if [ -n "$changes" ]; then
    printf 'Unexpected differences:\n%s\n' "$changes" >&2
    exit 1
fi
echo RSYNC_OK
