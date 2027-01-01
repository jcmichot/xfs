#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Reproduce the dev14.5 extra reuse workload, and independently audit every
# AG reverse-map leaf. No mounts on the host or physical devices.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable work directory}"
cd "$WORK"
seed=dev147-v5-rmap-seed
namespace=$ROOT/tests/dev14.5/run-namespace.sh
audit=$ROOT/tests/dev14.7/audit-rmap-ag.py
bash "$namespace" seed "$seed" v5-retire
python3 "$audit" "$seed" | tee "$seed-audit.txt"
for version in 14.5 15.2; do
    image=dev147-v5-reuse-$version
    test ! -e "$image" && test ! -L "$image"
    cp --sparse=always "$seed" "$image"
    XFS_RSYNC_REUSE=1 bash "$namespace" write "$image" "$version" "$image-write" v5-retire
    python3 "$audit" "$image" | tee "$image-audit.txt"
    python3 "$ROOT/tests/dev14.5/counters.py" v5-retire "$seed-seed.geometry" \
        "$image-write.counters" | tee "$image-counts.txt"
    bash "$namespace" read "$image" "$image-linux-ro" v5-retire
    bash "$namespace" linux-rw "$image" "$image-linux-rw" v5-retire
    python3 "$audit" "$image" | tee "$image-linux-audit.txt"
    rm -- "$image"
done
rm -- "$seed"
