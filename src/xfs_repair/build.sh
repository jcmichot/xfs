#!/bin/sh
# Build the native amd64 FreeBSD xfs_repair alpha from the bundled sources.
# Prerequisites: FreeBSD base clang, gmake and python3. No Linux emulator.
set -eu
case "$(uname -s):$(uname -m)" in
    FreeBSD:amd64) ;;
    *) echo "Use a FreeBSD amd64 build host" >&2; exit 1 ;;
esac
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$base"
if [ -e xfs_repair ]; then
    echo "Remove or move the existing xfs_repair first" >&2
    exit 1
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/xfs-repair-build.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
tar -xf xfsprogs_6.13.0.orig.tar.xz -C "$work"
tar -xf liburcu-0.15.2.tar.bz2 -C "$work"
cp build.py "$work/"
(
    cd "$work/xfsprogs-6.13.0"
    mkdir -p compat/asm compat/sys xfs
    patch -p1 < "$base/freebsd.patch"
    for h in include/*.h libxfs/*.h; do
        ln -sf "../$h" "xfs/${h##*/}"
    done
    ln -sf . include/disk
)
(
    cd "$work/userspace-rcu-0.15.2"
    CC="${CC:-cc}" ./configure --disable-shared --enable-static --prefix=/usr/local
    gmake -j "${JOBS:-4}" -C src
    gmake -C include DESTDIR="$work/urcu" install
    gmake -C src DESTDIR="$work/urcu" install
)
(cd "$work"; CC="${CC:-cc}" python3 build.py)
install -m 755 "$work/xfs_repair" "$base/xfs_repair"
echo "Built $base/xfs_repair"
