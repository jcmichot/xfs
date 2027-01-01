#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Fresh, private regular images only. The actual tests use real guest kernels.
set -euo pipefail
: "${ROOT:?}" "${WORK:?}"
cd "$WORK"
driver=$ROOT/tests/dev14.11/run-da.sh
auditor=$ROOT/tests/dev14.11/audit-da.py
bash "$driver" seed wide-seed.img
python3 "$auditor" wide-seed.img --select-cross --targets cross.targets \
    --selection cross.json > cross-selection.txt
python3 "$auditor" wide-seed.img --select-cross-live --targets cross-live.targets \
    --selection cross-live.json > cross-live-selection.txt
for version in 14.5 15.2; do
    for mode in cross cross-live; do
        if [[ $mode == cross ]]; then prefix=wide; else prefix=wide-live; fi
        log=$prefix-$version
        image=$log.img
        test ! -e "$image"
        cp --sparse=always wide-seed.img "$image"
        bash "$driver" cut "$image" "$version" "$log-cut" "$mode.targets" "$mode.targets"
        python3 "$auditor" "$image" --verify-cross "$mode.json" > "$log-cross.audit"
        bash "$driver" linux-rw "$image" "$log-linux-rw" "$mode.targets"
        python3 "$auditor" "$image" --verify-cross "$mode.json" > "$log-cross-linux.audit"
        rm "$image"
    done
done
# Prepare the recursive case with Linux mutations only. Keep both
# internal nodes until the normal FreeBSD module crosses the join threshold.
python3 "$auditor" wide-seed.img --select-compact 416 --targets compact.targets \
    --selection compact.json > compact-selection.txt
test ! -e compact-seed.img
cp --sparse=always wide-seed.img compact-seed.img
bash "$driver" linux-cut compact-seed.img compact-seed-linux-cut compact.targets
python3 "$auditor" compact-seed.img --select-recursive --targets recursive.targets \
    --selection recursive.json > recursive-selection.txt
sort -nu compact.targets recursive.targets > recursive-all.targets
for version in 14.5 15.2; do
    log=wide-recursive-$version
    image=$log.img
    test ! -e "$image"
    cp --sparse=always compact-seed.img "$image"
    bash "$driver" cut "$image" "$version" "$log-cut" recursive.targets recursive-all.targets
    python3 "$auditor" "$image" --verify-recursive recursive.json > "$log-recursive.audit"
    bash "$driver" linux-rw "$image" "$log-linux-rw" recursive-all.targets
    python3 "$auditor" "$image" --verify-recursive recursive.json > "$log-recursive-linux.audit"
    rm "$image"
done
