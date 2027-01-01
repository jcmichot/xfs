#!/bin/bash
# Host-side regression test, Debian 13 with QEMU and xfsprogs.
# Uses only newly created regular images, no block device arguments.
set -euo pipefail
umask 077
export LC_ALL=C
test "$#" = 0
: "${LINUX_KERNEL:?}" "${LINUX_MODULES:?}" "${BUSYBOX:?}"
: "${BSD14:?}" "${BSD15:?}" "${BUILD14:?}" "${BUILD15:?}" "${FAULT14:?}" "${FAULT15:?}"
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
. "$here/guests.sh"
work=$(mktemp -d "${TMPDIR:-/tmp}/xfs-freespace.XXXXXXXX")
cd "$work"
export TMPDIR=$PWD
cc -Wall -Werror -O2 -static "$here/seed.c" -o seed
sh "$here/fixtures.sh" > mkfs.txt
cd freespace.????????
cc -Wall -Werror -O2 -static "$root/tests/dir2/dir2.c" -o dir2
linux_guest seed prepare '' READY- 2 dec bin
for v in 14.5 15.2; do
    for f in dec bin; do
        cp --sparse=always -- "$f" "$f-$v"
        cp --sparse=always -- "$f" "$f-fault-$v"
    done
done
run_release() (
    v=$1
    case $v in
        14.5) sys=$BSD14; build=$BUILD14; fault=$FAULT14;;
        15.2) sys=$BSD15; build=$BUILD15; fault=$FAULT15;;
    esac
    bsd_guest native "$v-normal" "$build" DONE_SPACE "dec-$v" "bin-$v"
    offline "dec-$v" "bin-$v"
    linux_guest linux-check "$v-linux-readback" ',readonly=on' READBACK_OK 2 "dec-$v" "bin-$v"
    bsd_guest fault "$v-space-fault" "$fault" DONE_FAULT "dec-fault-$v" "bin-fault-$v"
    linux_guest replay "$v-space-replay" '' REPLAY_OK 2 "dec-fault-$v" "bin-fault-$v"
    offline "dec-fault-$v" "bin-fault-$v"
    echo "PASS-$v"
)
run_release 14.5 >14.5.status 2>&1 &
first=$!
run_release 15.2 >15.2.status 2>&1 &
second=$!
failed=0
wait "$first" || failed=1
wait "$second" || failed=1
cat 14.5.status 15.2.status
echo "Review reports under $PWD"
exit "$failed"
