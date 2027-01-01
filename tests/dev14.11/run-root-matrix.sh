#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Requires the separately built stopcommit diagnostic modules.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
seed=v4-256.img
test -f "$seed" && test ! -L "$seed"
python3 "$ROOT/tests/dev14.11/audit-da.py" "$seed" --path /node \
    --select-root-collapse --targets root.targets --selection root.selection.json
for version in 14.5 15.2; do
    bash "$ROOT/tests/dev14.11/run-root-fault.sh" "$version" "$seed" root.targets root.selection.json
done
