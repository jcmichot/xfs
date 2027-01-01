#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Fresh Linux seed, independent copies, clean unmount and repair between phases.
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable work directory}"
cd "$WORK"
driver=$ROOT/tests/dev14.8/run-leaf1.sh
seed=dev148-leaf1-seed.img
bash "$driver" seed "$seed"
for version in 14.5 15.2; do
    image=dev148-leaf1-$version.img
    test ! -e "$image" && test ! -L "$image"
    cp --sparse=always "$seed" "$image"
    for phase in partial empty reuse; do
        bash "$driver" "$phase" "$image" "$version" "$phase-$version"
    done
    bash "$driver" read "$image" "read-$version"
    bash "$driver" linux-rw "$image" "linux-rw-$version"
    rm -- "$image"
done
rm -- "$seed"
