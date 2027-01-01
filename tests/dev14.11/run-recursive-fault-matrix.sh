#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Requires the Linux-prepared compact fixture from run-da-matrix.sh.
# Linux can collapse the DA root one leaf earlier than this alpha;
# therefore use the normal FreeBSD module for the last preparation.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
driver=$ROOT/tests/dev14.11/run-da.sh
auditor=$ROOT/tests/dev14.11/audit-da.py
test -f compact-seed.img && test ! -L compact-seed.img
test ! -e recursive-fault-seed-freebsd.img
python3 "$auditor" compact-seed.img --select-recursive-prepare \
    --targets recursive-prep.targets --selection recursive-prep.json
cp --sparse=always compact-seed.img recursive-fault-seed-freebsd.img
sort -nu compact.targets recursive-prep.targets > recursive-prep-all.targets
bash "$driver" cut recursive-fault-seed-freebsd.img 14.5 recursive-fault-seed-freebsd-prepare \
    recursive-prep.targets recursive-prep-all.targets
grep 'DA_AUDIT depth=2 .*index_pages=386 ' recursive-fault-seed-freebsd-prepare.audit
python3 "$auditor" recursive-fault-seed-freebsd.img --select-recursive-fault \
    --targets recursive-fault.targets --selection recursive-fault.json
sort -nu recursive-prep-all.targets recursive-fault.targets > recursive-fault-all.targets
for version in 14.5 15.2; do
    bash "$ROOT/tests/dev14.11/run-recursive-fault.sh" "$version" recursive-fault-seed-freebsd.img \
        recursive-fault.targets recursive-fault.json recursive-fault-all.targets
done
