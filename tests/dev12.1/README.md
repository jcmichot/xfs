# dev12.1 build regression

The original dev12 source fails the FreeBSD kernel warning set:
`replay_rename()` casts two const pointers to `char *` for the
FreeBSD `componentname` interface.

The fix copies both length-prefixed names into writable 256-byte local
buffers, keeping the on-disk input immutable and preserving the explicit
name lengths. The warning is not suppressed.

- `before-14.5.log`: reproduced failure using the original source and
  Clang 19 with `-Wcast-qual -Werror`.
- `cross-build.txt`: strict compile/link results with the matching
  FreeBSD 14.5 and 15.2 kernel sources, normal and fault-injection builds.
- The shipped modules are the normal cross-built variants.
- No new claim of on-disk compatibility or journal replay validation:
  the pre-existing V4/V5 results in this archive describe dev12 or
  earlier snapshots.

The additional kernel diagnostics are enabled in
`tests/legacy/cross-build.sh`.

## Native build attempt

`14.5-native.log` records a boot under FreeBSD 14.5-RELEASE amd64.
Native `make` generated all three vnode headers and invoked the kernel
compiler with `-Wcast-qual -Werror`. The QEMU process was killed by the
execution environment during compilation; no completion or module-load
marker was obtained. The guest also emitted a nonfatal missing
`/usr/sys/conf/newvers.sh` message from its synthetic source layout.
Native 15.2 testing was cancelled. Neither native build nor module
loading is claimed as validated on this snapshot.
