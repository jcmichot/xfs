#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
seed=deep-seed.img
test -f "$seed" && test ! -L "$seed"
for version in 14.5 15.2; do
    image=refill-$version.img
    test ! -e "$image"
    cp --sparse=always "$seed" "$image"
    python3 "$ROOT/tests/dev14.10/audit-dir2.py" "$image" --select tail \
        --targets "refill-$version.targets" > "refill-$version.selection"
    bash "$ROOT/tests/dev14.10/run-deep.sh" cut "$image" "$version" "refill-$version-cut" \
        "refill-$version.targets" "refill-$version.targets"
    bash "$ROOT/tests/dev14.10/run-deep-refill.sh" refill "$image" "$version" "refill-$version-write" "refill-$version.targets"
    bash "$ROOT/tests/dev14.10/run-deep-refill.sh" linux-rw "$image" "refill-$version-linux-rw"
    rm "$image"
done
