#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?source tree}" "${WORK:?private sparse-capable workspace}"
cd "$WORK"
seed=dev149-orphan-bmap-seed
bash "$ROOT/tests/dev14.6/run-retirement.sh" seed "$seed"
for version in 14.5 15.2; do
    ORPHAN_SEED="$seed" bash "$ROOT/tests/dev14.9/run-orphan.sh" v5 "$version" bmap
done
rm "$seed"
