#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Use a dedicated, empty, sparse-file-capable work directory only.
# No host filesystem mount, no host device; all mutations are guest-only.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private working directory}"
cd "$WORK"
namespace=$ROOT/tests/dev14.3/run-v4-namespace.sh
rsync_test=$ROOT/tests/dev14.4/run-rsync.sh
v5_test=$ROOT/tests/dev14.2/run-v5.sh
window_test=$ROOT/tests/dev14.2/run-window.sh
directory_test=$ROOT/tests/dev14.2/run-directory.sh

for profile in 20tb 20tib; do
    case "$profile" in
        20tb)
            last_ag=18; shift_bits=32; capacity=19999995985920
            ag_blocks=268435455; inode_size=256; ftype=0; entries=7 ;;
        20tib)
            last_ag=31; shift_bits=31; capacity=21990232555520
            ag_blocks=167772160; inode_size=512; ftype=1; entries=18 ;;
    esac
    seed=v4-$profile-seed
    bash "$namespace" seed "$seed" "$last_ag" "$shift_bits" "$capacity" \
        "$ag_blocks" "$inode_size" "$ftype"
    for version in 14.5 15.2; do
        image=v4-$profile-$version
        test ! -e "$image" && test ! -L "$image"
        cp --sparse=always "$seed" "$image"
        bash "$namespace" write "$image" "$last_ag" "$shift_bits" "$version" "$image-namespace"
        python3 "$ROOT/tests/dev14.3/mapcheck.py" "$seed-seed.geometry" "$image-namespace.map" \
            | tee "$image-physical.txt"
        bash "$namespace" read "$image" "$last_ag" "$shift_bits" "$image-namespace-read"
        bash "$rsync_test" write "$image" "$version" "$image-rsync" rw,v4write "$entries" prepared
        bash "$rsync_test" read "$image" "$image-rsync-read" "$entries"
        bash "$rsync_test" linux-rw "$image" "$image-rsync-linux-rw" "$entries"
        rm -- "$image"
    done
    rm -- "$seed"

    # Preserve the multiextent preallocation and high-offset V4 data path.
    seed=v4-window-$profile-seed
    bash "$window_test" seed "$seed" "$last_ag" "$shift_bits" "$capacity" \
        "$ag_blocks" "$inode_size" "$ftype"
    boundary=$(sed -nE 's/^2:\[([0-9]+)\].*/\1/p' "$seed-seed.geometry")
    test -n "$boundary"
    for version in 14.5 15.2; do
        image=v4-window-$profile-$version
        test ! -e "$image" && test ! -L "$image"
        cp --sparse=always "$seed" "$image"
        bash "$window_test" write "$image" "$last_ag" "$shift_bits" "$version" "$image-write" "$boundary"
        bash "$window_test" read "$image" "$last_ag" "$shift_bits" "$image-linux-read" "$boundary"
        rm -- "$image"
    done
    rm -- "$seed"
done

# Linux V5, including sparse inodes, RMAP, FINOBT, and bigtime.
# reflink is disabled in this namespace workload; CoW has separate tests.
bash "$rsync_test" seed v5-seed 536870912 -m crc=1,rmapbt=1,reflink=0 \
    -i size=512 -l size=64m -d agcount=4
for version in 14.5 15.2; do
    image=v5-linux-$version
    test ! -e "$image" && test ! -L "$image"
    cp --sparse=always v5-seed "$image"
    bash "$rsync_test" write "$image" "$version" "$image-rsync" rw 0
    bash "$rsync_test" read "$image" "$image-linux-read" 0
    bash "$rsync_test" linux-rw "$image" "$image-linux-rw" 0
    rm -- "$image"

    # Preserve the 16 child creations/renames and 32 cross-parent moves.
    image=v5-directory-$version
    test ! -e "$image" && test ! -L "$image"
    cp --sparse=always v5-seed "$image"
    bash "$directory_test" write "$image" "$version" "$image-write" '/directories rename' read
    bash "$directory_test" read "$image" "$image-linux-read" read
    rm -- "$image"

    # Independent native V5 formatter, short final AG and eight operations.
    image=v5-native-$version
    bash "$v5_test" format "$image" "$version" "$image-format"
    bash "$v5_test" write "$image" "$version" "$image-write"
    bash "$v5_test" read "$image" "$image-linux-read"
    rm -- "$image"
done
rm -- v5-seed
