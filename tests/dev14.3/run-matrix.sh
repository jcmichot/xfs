#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Independent large-image acceptance matrix. WORK must be a dedicated
# sparse-capable filesystem (e.g. tmpfs) with a regular file capacity
# above 20 TiB. Existing names are never overwritten by the seed step.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private working directory}"
cd "$WORK"
runner=$ROOT/tests/dev14.3/run-v4-namespace.sh
for profile in 20tb 20tib; do
    case "$profile" in
        20tb) group=18; shift_bits=32; capacity=19999995985920; ag_blocks=268435455; inode_size=256; ftype=0 ;;
        20tib) group=31; shift_bits=31; capacity=21990232555520; ag_blocks=167772160; inode_size=512; ftype=1 ;;
    esac
    seed=mkfs-$profile
    bash "$runner" seed "$seed" "$group" "$shift_bits" "$capacity" "$ag_blocks" "$inode_size" "$ftype"
    for version in 14.5 15.2; do
        image=actual-$profile-$version
        test ! -e "$image" && test ! -L "$image"
        cp --sparse=always "$seed" "$image"
        bash "$runner" write "$image" "$group" "$shift_bits" "$version" "$image-test"
        python3 "$ROOT/tests/dev14.3/mapcheck.py" "$seed-seed.geometry" "$image-test.map" | tee "$image-physical.txt"
        bash "$runner" read "$image" "$group" "$shift_bits" "$image-linux-read"
        bash "$runner" linux-rw "$image" "$group" "$shift_bits" "$image-linux-rw"
        rm -f -- "$image"
    done
    rm -f -- "$seed"
done
