#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Use actual upstream rsync for cancellation, restart, delta transfer,
# metadata/data verification and --delete on Linux-created sparse images.
# Must be an isolated directory on a filesystem allowing xfs_repair's
# direct I/O at 512-byte alignment. No host mounts or real devices.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable work directory}"
cd "$WORK"
test_script=$ROOT/tests/dev14.7/run-sparse-rsync.sh
profiles=("$@")
if (( ! ${#profiles[@]} )); then profiles=(20tb 20tib v5); fi
for profile in "${profiles[@]}"; do
    seed=dev147-sparse-$profile-seed
    bash "$test_script" seed "$seed" "$profile"
    for version in 14.5 15.2; do
        image=dev147-sparse-$profile-$version
        test ! -e "$image" && test ! -L "$image"
        cp --sparse=always "$seed" "$image"
        bash "$test_script" interrupt "$image" "$version" "$image-interrupt" "$profile"
        bash "$test_script" resume "$image" "$version" "$image-resume" "$profile"
        bash "$test_script" read "$image" "$image-linux-ro"
        bash "$test_script" linux-rw "$image" "$image-linux-rw"
        if [[ $profile == v5 ]]; then
            python3 "$ROOT/tests/dev14.7/audit-rmap-ag.py" "$image" |
                tee "$image-audit.txt"
        fi
        rm -- "$image"
    done
    rm -- "$seed"
done
