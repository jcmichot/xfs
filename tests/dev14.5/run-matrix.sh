#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Normal tests. All data devices are regular sparse files, never host disks.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?empty private sparse-capable work directory}"
cd "$WORK"
namespace=$ROOT/tests/dev14.5/run-namespace.sh
window=$ROOT/tests/dev14.2/run-window.sh
native=$ROOT/tests/dev14.2/run-v5.sh
rsync_test=$ROOT/tests/dev14.4/run-rsync.sh
counters=$ROOT/tests/dev14.5/counters.py

for profile in 20tb 20tib; do
    case "$profile" in
        20tb)
            final_ag=18; inode_shift=32; capacity=19999995985920
            ag_blocks=268435455; inode_size=256; ftype=0 ;;
        20tib)
            final_ag=31; inode_shift=31; capacity=21990232555520
            ag_blocks=167772160; inode_size=512; ftype=1 ;;
    esac
    seed=dev145-v4-$profile-seed
    bash "$namespace" seed "$seed" "$profile"
    for version in 14.5 15.2; do
        image=dev145-v4-$profile-$version-final
        test ! -e "$image" && test ! -L "$image"
        cp --sparse=always "$seed" "$image"
        bash "$namespace" write "$image" "$version" "$image-write" v4
        python3 "$counters" v4 "$seed-seed.geometry" "$image-write.counters" |
            tee "$image-counts.txt"
        bash "$namespace" read "$image" "$image-linux-ro" v4
        bash "$namespace" linux-rw "$image" "$image-linux-rw" v4
        rm -- "$image"
    done
    rm -- "$seed"

    seed=dev145-window-$profile-seed
    bash "$window" seed "$seed" "$final_ag" "$inode_shift" "$capacity" \
        "$ag_blocks" "$inode_size" "$ftype"
    boundary=$(sed -nE 's/^2:\[([0-9]+)\].*/\1/p' "$seed-seed.geometry")
    test -n "$boundary"
    for version in 14.5 15.2; do
        image=dev145-window-$profile-$version
        test ! -e "$image" && test ! -L "$image"
        cp --sparse=always "$seed" "$image"
        bash "$window" write "$image" "$final_ag" "$inode_shift" "$version" "$image-write" "$boundary"
        bash "$window" read "$image" "$final_ag" "$inode_shift" "$image-linux-read" "$boundary"
        rm -- "$image"
    done
    rm -- "$seed"
done

seed=dev145-v5-retire-seed
bash "$namespace" seed "$seed" v5-retire
for version in 14.5 15.2; do
    image=dev145-v5-retire-$version-final
    test ! -e "$image" && test ! -L "$image"
    cp --sparse=always "$seed" "$image"
    bash "$namespace" write "$image" "$version" "$image-write" v5-retire
    python3 "$counters" v5-retire "$seed-seed.geometry" "$image-write.counters" |
        tee "$image-counts.txt"
    bash "$namespace" read "$image" "$image-linux-ro" v5-retire
    bash "$namespace" linux-rw "$image" "$image-linux-rw" v5-retire
    rm -- "$image"
done
rm -- "$seed"

# Preserve the previous real rsync archive and hard-link workloads.
seed=dev145-v5-seed
bash "$namespace" seed "$seed" v5
for version in 14.5 15.2; do
    image=dev145-rsync-v5-$version
    test ! -e "$image" && test ! -L "$image"
    cp --sparse=always "$seed" "$image"
    bash "$rsync_test" write "$image" "$version" "$image-write" rw 0
    bash "$rsync_test" read "$image" "$image-linux-ro" 0
    bash "$rsync_test" linux-rw "$image" "$image-linux-rw" 0
    rm -- "$image"

    image=dev145-native-$version
    bash "$native" format "$image" "$version" "$image-format"
    bash "$native" write "$image" "$version" "$image-write"
    bash "$native" read "$image" "$image-linux-read"
    rm -- "$image"
done
rm -- "$seed"
