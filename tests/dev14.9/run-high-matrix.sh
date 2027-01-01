#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable workspace}"
cd "$WORK"
for profile in 20tb 20tib; do
    case "$profile" in
        20tb) final_ag=18; shift=32; capacity=19999995985920; ag_blocks=268435455; inode_size=256; ftype=0;;
        20tib) final_ag=31; shift=31; capacity=21990232555520; ag_blocks=167772160; inode_size=512; ftype=1;;
    esac
    seed=dev149-orphan-high-$profile-seed
    bash "$ROOT/tests/dev14.2/run-window.sh" seed "$seed" "$final_ag" "$shift" "$capacity" "$ag_blocks" "$inode_size" "$ftype"
    for version in 14.5 15.2; do
        ORPHAN_SEED="$seed" bash "$ROOT/tests/dev14.9/run-orphan.sh" "$profile" "$version" high
    done
    rm "$seed"
done
