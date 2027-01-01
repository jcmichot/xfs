#!/bin/sh
# Native build recipe. Run from the source tree root in a disposable
# FreeBSD guest with matching kernel sources. Never install on the host.
set -eu
test "$(uname -s)" = FreeBSD
case "$(uname -r)" in 14.5-*|15.2-*) ;; *) exit 2;; esac
out=$(mktemp -d /tmp/xfs-guest.XXXXXXXX)
echo "Guest binaries in $out"
make -C src clean
case "${1:-normal}" in
normal) make -C src ;;
fault) make -C src CFLAGS+=-DXFS_FAULT_INJECTION ;;
*) exit 2 ;;
esac
cp "$(make -C src -V .OBJDIR)/xfs.ko" "$out/"
cc -O2 -Wall -Werror -o "$out/newfs_xfs" src/newfs_xfs.c
cc -O2 -Wall -Werror -o "$out/exercise" tests/large/exercise.c
cc -O2 -Wall -Werror -o "$out/frag" tests/fragmented/frag.c
cc -O2 -Wall -Werror -o "$out/dir2" tests/dir2/dir2.c
for name in legacy span; do
    cc -O2 -Wall -Werror -o "$out/$name" "tests/legacy/$name.c"
done
