# Installation regression

This maintenance snapshot changes the build/install recipe and documentation
only. The kernel implementation, formatter source, and supplied binaries
are byte-identical to dev12.1.

The native staged-install test uses the matching prebuilt `xfs.ko` and
`newfs_xfs` copied into a writable guest build directory, then invokes
the new Makefile on the FreeBSD kernel. The standard installation hooks
run as root with `DESTDIR` set and `NO_XREF=yes`, without writing the
guest's live kernel directory or loading the module. All installed files
are compared byte-for-byte against their sources. The installed formatter
also executes a no-write `-N` format check. A missing repair executable
case must fail without installing either the module or formatter.

The first 14.5 native formatter build attempt was terminated by the
execution environment. An initial staging attempt also failed due to
missing password database files in the minimal boot ISO. The second
staging setup contains the normal FreeBSD account databases. These
infrastructure failures are preserved separately in the log directory;
they are not source-code compiler or install-target failures.

Reproduce after building the project on a disposable FreeBSD guest:

```sh
cd src
make
stage=$(mktemp -d /tmp/xfs-stage.XXXXXXXX)
make install DESTDIR="$stage" NO_XREF=yes
rel=$(uname -r | cut -d- -f1)
obj=$(make -V .OBJDIR)
cmp "$obj/xfs.ko" "$stage/boot/kernel/xfs.ko"
cmp "$obj/newfs_xfs" "$stage/usr/local/sbin/newfs_xfs"
cmp "../bin/$rel/xfs_repair" "$stage/usr/local/sbin/xfs_repair"
"$stage/usr/local/sbin/newfs_xfs" -N -s 512 "$stage/dry-run.xfs"
test ! -e "$stage/dry-run.xfs"
```

The live `kldxref` action is intentionally omitted from the staged
test. The normal install target retains the standard FreeBSD action.

## Final results (amd64 GENERIC guests)

| Release | Staged install | Byte comparison | Formatter dry-run | Missing repair refused |
| --- | --- | --- | --- | --- |
| 14.5-RELEASE | PASS | PASS | PASS | PASS |
| 15.2-RELEASE | PASS | PASS | PASS | PASS |

See the complete `14.5.log` and `15.2.log` serial transcripts.
