#!/bin/bash
set -eu
# Inputs: root, here, T and per-release paths supplied by the lab harness.
v=$1
sys=$D/vm$v
build=$(cat "$v-fault.out")
. "$here/guests.sh"
cd "$T"/freespace.????????
for f in dec bin; do cp --sparse=always "$f" "$f-fault-$v"; done
bsd_guest fault "$v-space-fault" "$build" DONE_FAULT "dec-fault-$v" "bin-fault-$v"
linux_guest replay "$v-space-replay" '' REPLAY_OK 2 "dec-fault-$v" "bin-fault-$v"
offline "dec-fault-$v" "bin-fault-$v"
echo PASS
