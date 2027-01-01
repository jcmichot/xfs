#!/bin/bash
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
for profile in 20tb 20tib; do
    case "$profile" in
        20tb) final_ag=18; inode_shift=32; capacity=19999995985920; ag_blocks=268435455; inode_size=256; ftype=0;;
        20tib) final_ag=31; inode_shift=31; capacity=21990232555520; ag_blocks=167772160; inode_size=512; ftype=1;;
    esac
    seed=dev149-window-$profile-seed
    bash "$ROOT/tests/dev14.2/run-window.sh" seed "$seed" "$final_ag" "$inode_shift" "$capacity" "$ag_blocks" "$inode_size" "$ftype"
    boundary=$(sed -nE 's/^2:\[([0-9]+)\].*/\1/p' "$seed-seed.geometry")
    test -n "$boundary"
    for version in 14.5 15.2; do
        image=dev149-window-$profile-$version
        test ! -e "$image"
        cp --sparse=always "$seed" "$image"
        bash "$ROOT/tests/dev14.2/run-window.sh" write "$image" "$final_ag" "$inode_shift" "$version" "$image-write" "$boundary"
        bash "$ROOT/tests/dev14.2/run-window.sh" read "$image" "$final_ag" "$inode_shift" "$image-linux-read" "$boundary"
        rm "$image"
    done
    rm "$seed"
done
for version in 14.5 15.2; do
    image=dev149-native-$version
    bash "$ROOT/tests/dev14.2/run-v5.sh" format "$image" "$version" "$image-format"
    bash "$ROOT/tests/dev14.2/run-v5.sh" write "$image" "$version" "$image-write"
    bash "$ROOT/tests/dev14.2/run-v5.sh" read "$image" "$image-linux-read"
    python3 "$ROOT/tests/dev14.7/audit-rmap-ag.py" "$image" | tee "$image-audit.txt"
    rm "$image"
done
