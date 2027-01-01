#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
driver=$ROOT/tests/dev14.10/run-deep.sh
seed=deep-seed.img
test -f "$seed" && test ! -L "$seed"
versions=("$@")
if (( ! ${#versions[@]} )); then versions=(14.5 15.2); fi
for version in "${versions[@]}"; do
    case "$version" in 14.5|15.2) ;; *) exit 2 ;; esac
    image=deep-$version.img
    test ! -e "$image"
    cp --sparse=always "$seed" "$image"
    for phase in tail last first-merge; do
        log=deep-$version-$phase
        python3 "$ROOT/tests/dev14.10/audit-dir2.py" "$image" --select "$phase" \
            --targets "$log.targets" > "$log.selection"
        cat deep-"$version"-*.targets | sort -nu > "$log.all-targets"
        bash "$driver" cut "$image" "$version" "$log" "$log.targets" "$log.all-targets"
    done
    bash "$driver" linux-rw "$image" "deep-$version-linux-rw" "deep-$version-first-merge.all-targets"
    rm "$image"
done
