#!/bin/bash
# Cross-build with prepared amd64 FreeBSD sysroots. See README.md.
set -eu
v=${1:?FreeBSD release required}
case $v in 14.5|15.2) ;; *) exit 2;; esac
: "${KERNEL_SRC:?Path to FreeBSD sys directory}"
: "${SYSROOT:?Matching FreeBSD userland root}"
: "${VNODE_HEADERS:?Directory containing matching vnode_if headers}"
o=$(mktemp -d "${TMPDIR:-/tmp}/xfs-build.XXXXXXXX")
echo "$o"
ln -s "$KERNEL_SRC/amd64/include" "$o/machine"
ln -s "$KERNEL_SRC/x86/include" "$o/x86"
cp "$VNODE_HEADERS"/vnode_if*.h "$o/"
flags=()
case ${2:-normal} in
    normal) ;;
    fault) flags+=(-DXFS_FAULT_INJECTION) ;;
    fault-partial) flags+=(-DXFS_FAULT_INJECTION -DXFS_TEST_PARTIAL) ;;
    *) exit 2 ;;
esac
target=x86_64-unknown-freebsd$v
clang-19 -target "$target" -ffreestanding -Wall -Werror -Wcast-qual -Wstrict-prototypes \
    -Wmissing-prototypes -Wpointer-arith -Wundef -Wmissing-include-dirs -O2 -fno-common \
    -fno-strict-aliasing -fno-omit-frame-pointer -fno-stack-protector \
    -mno-red-zone -mcmodel=kernel -fno-pic -mno-sse -mno-mmx -msoft-float \
    -fmacro-prefix-map=src/=alpha/src/ -D_KERNEL -DKLD_MODULE -nostdinc -I"$o" -I"$KERNEL_SRC" \
    -I"$KERNEL_SRC/contrib/ck/include" -std=gnu17 "${flags[@]}" \
    -c src/xfs.c -o "$o/xfs.o"
ld.lld-19 -r -o "$o/xfs.ko" "$o/xfs.o"
for f in src/newfs_xfs.c tests/large/exercise.c tests/legacy/{legacy,span}.c tests/fragmented/frag.c tests/dir2/dir2.c; do
    name=$(basename "$f" .c)
    clang-19 -target "$target" --sysroot="$SYSROOT" -O2 -Wall -Werror \
        -c "$f" -o "$o/$name.o"
    ld.lld-19 -o "$o/$name" --dynamic-linker /libexec/ld-elf.so.1 \
        "$SYSROOT/usr/lib/crt1.o" "$SYSROOT/usr/lib/crti.o" "$o/$name.o" \
        "$SYSROOT/lib/libc.so.7" "$SYSROOT/usr/lib/libc_nonshared.a" \
        "$SYSROOT/usr/lib/crtn.o"
done
