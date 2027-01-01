#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Empty a Linux-created DIR2 BMAP using real rsync, then remove the
# directory itself and verify independent free-space reuse.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
seed=v4-256.img
test -f "$seed" && test ! -L "$seed"
driver=$ROOT/tests/dev14.11/run-empty.sh
for version in 14.5 15.2; do
    log=empty-256-$version
    image=$log.img
    test ! -e "$image"
    cp --sparse=always "$seed" "$image"
    xfs_db -r -f -c 'sb 0' -c 'p icount ifree fdblocks' "$image" > "$log.before.counters"
    python3 "$ROOT/tests/dev14.11/audit-da.py" "$image" --path /bmap > "$log.before.audit"
    bash "$driver" mutate "$image" "$version" "$log-mutate"
    bash "$driver" linux-rw "$image" "$log-linux-rw"
    python3 "$ROOT/tests/dev14.9/audit-orphans.py" "$image" empty > "$log.agi"
    rm "$image"
done
