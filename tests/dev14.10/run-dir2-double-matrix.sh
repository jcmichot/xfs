#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
for inode_size in 256 512; do
    seed=v4-$inode_size.img
    test -f "$seed" && test ! -L "$seed"
    for version in 14.5 15.2; do
        log=double-$inode_size-$version
        image=$log.img
        test ! -e "$image"
        cp --sparse=always "$seed" "$image"
        bash "$ROOT/tests/dev14.10/run-dir2-double-rename.sh" mutate "$image" "$version" "$log-mutate"
        bash "$ROOT/tests/dev14.10/run-dir2-double-rename.sh" linux-rw "$image" "$log-linux-rw"
        rm "$image"
    done
done
