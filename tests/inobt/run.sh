#!/bin/bash
# Host side only. All QEMU data drives are generated under a fresh directory.
set -euo pipefail
umask 077
export LC_ALL=C
test "$#" = 0 || exit 2
: "${LINUX_KERNEL:?Debian kernel}" "${LINUX_MODULES:?Kernel modules}" "${BUSYBOX:?Static BusyBox}"
: "${BSD14:?14.5 sysroot}" "${BSD15:?15.2 sysroot}"
: "${BUILD14:?14.5 normal build}" "${BUILD15:?15.2 normal build}"
: "${FAULT14:?14.5 fault build}" "${FAULT15:?15.2 fault build}"
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
. "$here/guests.sh"
work=$(mktemp -d "${TMPDIR:-/tmp}/xfs-inobt.XXXXXXXX")
cd "$work"
export TMPDIR=$PWD
echo "Disposable test directory $PWD"
cc -Wall -Werror -O2 -static "$root/tests/dir2/dir2.c" -o dir2
bash "$here/fixtures.sh" >mkfs.txt
cd inobt.????????
linux_guest seed prepare '' READY- 2 dec bin
python3 "$here/clone.py" deepen
linux_guest deepen deepen '' READY- 2 dec-deep bin-deep
python3 "$here/verify.py" dec bin dec-deep bin-deep >maps.txt
python3 "$here/clone.py" guests
truncate -s 20000000000000 v5-14.5
truncate -s 20T v5-15.2
bash -e "$here/extra-inputs.sh" >extra-mkfs.txt
# Separate clones for each release allow independent guests.
run_release() (
    local v=$1
    case $v in
        14.5) sys=$BSD14; build=$BUILD14; fault=$FAULT14;;
        15.2) sys=$BSD15; build=$BUILD15; fault=$FAULT15;;
    esac
    images=(dec-$v bin-$v dec-deep-$v bin-deep-$v v5-$v)
    bsd_guest native "$v-normal" "$build" DONE_INOBT "${images[@]}"
    offline "${images[@]}"
    linux_guest linux-check "$v-check" ',readonly=on' VERIFIED- 5 "${images[@]}"
    python3 "$here/verify.py" "${images[@]:0:4}" >>"$v-maps.txt"

    echo "PASS-$v-normal"
    images=(dec-fault-$v bin-fault-$v dec-deep-fault-$v bin-deep-fault-$v)
    bsd_guest fault "$v-fault" "$fault" DONE_FAULT "${images[@]}"
    linux_guest replay "$v-replay" '' REPLAY_OK- 4 "${images[@]}"
    test "$(grep -c 'Ending recovery' "$v-replay.txt")" = 4
    offline "${images[@]}"
    python3 "$here/verify.py" "${images[@]}" >>"$v-maps.txt"

    echo "PASS-$v-fault"
    # Use the existing V5 and span workload from the previous test suite.
    (
        here=$root/tests/dir2
        images=(ld-$v lb-$v extra-$v span-$v)
        bsd_guest extra "$v-extra" "$build" DONE_EXTRA "${images[@]}"
        offline "${images[@]}"
        linux_guest extra-check "$v-extracheck" ',readonly=on' VERIFIED- 4 "${images[@]}"
    )
    for file in v5-$v ld-$v lb-$v extra-$v; do
        echo "$file" >>"$v-extra-maps.txt"
        python3 "$root/tests/large/mapcheck.py" "$file" >>"$v-extra-maps.txt"
    done
    python3 "$root/tests/legacy/spancheck.py" "span-$v" >>"$v-extra-maps.txt"
    echo "PASS-$v-extra"
)
run_release 14.5 >14.5.status 2>&1 &
first=$!
run_release 15.2 >15.2.status 2>&1 &
second=$!
failed=0
wait "$first" || failed=1
wait "$second" || failed=1
cat 14.5.status 15.2.status | tee status.txt
test "$failed" = 0
cat 14.5-maps.txt 15.2-maps.txt >>maps.txt
cat 14.5-extra-maps.txt 15.2-extra-maps.txt >extra-maps.txt
echo "Review reports under $PWD"
