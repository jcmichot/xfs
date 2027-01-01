#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Must be run from a fresh private sparse-image work directory with builds linked.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
driver=$ROOT/tests/dev14.10/run-dir2.sh
for inode_size in 256 512; do
    seed=v4-$inode_size.img
    bash "$driver" seed "$seed" "v4-$inode_size"
    for version in 14.5 15.2; do
        log=dir2-$inode_size-$version-revised
        image=$log.img
        test ! -e "$image"
        cp --sparse=always "$seed" "$image"
        for phase in partial refill rsync; do
            bash "$driver" "$phase" "$image" "$version" "$log-$phase"
        done
        bash "$driver" read "$image" "$log-linux-ro"
        bash "$driver" linux-rw "$image" "$log-linux-rw"
        rm "$image"
    done
done
