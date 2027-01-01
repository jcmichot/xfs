# Linux interoperability and rename regression — alpha.0.2-dev14

**ALPHA. Use only disposable regular-file images in isolated, networkless
guests. Never use a production disk or the only copy of any data.**

## Changes

This release merges dev12.4 and dev13. It retains dev12.1 build fixes,
dev12.2 installation, dev12.3 metadata and inode usage accounting, and
dev12.4's single-directory-page RMAP allocation and indexed rename
corrections. The V4 right-edge truncation implementation and historical
20 TB / 20 TiB tests from dev13 are included unchanged.

- Permit same-parent replacement in large V5 DA/BMAP directories.
  Defer relocation of other entries until the source and destination
  modifications have committed. Only replace a regular file whose
  inode and allocated blocks can be retired within one transaction.
- Permit cross-parent regular-file rename to an absent name in Leaf1,
  bounded DA_NODE and large DA_NODE parents; share the existing
  directory editor, log the right buffer types and include the
  allocator's additional RMAP log regions.
- For cross-parent replacement stage the source parent, source removal,
  destination retarget and victim inode retirement before the single
  journal commit. Merge coincident inode-block snapshots before writing
  home blocks. Retain the source inode number. No unlink-then-rename.
- When allocating the first extent, skip AGs whose BNO/CNT/RMAP roots
  are no longer in the positions supported by the current writer.
  A Linux RMAP split can move the root away from block 5. This is
  allocation fallback, not general mutation of relocated roots.
- Accept large directories holding an empty reserved attribute fork;
  respect the existing BMAP fork boundary. Reject populated forks
  on this mutation path.

VFS write permission checks also accept the supported large directory
format. Open or multiply linked targets and general Linux allocator
layouts are not covered. Allocation in a previously unsupported
existing file's extent AG remains restricted.

## Executed regression

The first test uses a 512 MiB native FreeBSD-created V5 volume (14.5)
and an empty Linux-created V5 volume (15.2), with four allocation groups.
The initial pre-final modules complete the test: 3,037 filler files,
102 ordinary files each created with mkstemp, written with 8,192 bytes,
changed with fchmod/futimens, and renamed first to a previously absent
name and then over the first copy. Five pairs of different parent
formats are each exercised with an absent destination and replacement.
Verify inode identity and data, then clean unmount and FreeBSD
read-only remount. Both Debian xfsprogs 6.13.0 repair checks return 0.
The 14.5 baseline also passes Linux read-write remount and repair.

The first Linux-format attempt used sparse=0, rootino=96, incompat=0x29.
The existing RW feature gate correctly refused this profile. It is
not included in the supported write profile. Retry with sparse=1,
rootino=128 and incompat=0x2b succeeds.

The stronger test uses Linux 6.12.117 on Debian 13 to populate a
separate 512 MiB XFS V5 image, with 7,137 original filler files in
five directories. The largest contains 6,500 files with 180-character
names and 8,192 bytes of data each; fsync forces Linux to allocate
the data rather than delay allocation. Its BMAP contains **325
extents**, with an empty reserved attribute fork (forkoff=24). AG0's
RMAP root has relocated to block 7. The first attempted FreeBSD
workload failed on a new file allocation; the allocation fallback
then let all four smaller parent cases succeed. The next limit,
the reserved empty attribute fork, was corrected to reach the large
parent. Repair returned zero on each safely unmounted failed attempt.

With the **final modules**, on independent copies of the Linux seed:

| Operation | FreeBSD 14.5 | FreeBSD 15.2 |
|---|---|---|
| 102 first-copy and 102 replacement renames | PASS | PASS |
| Five cross-parent pairs, absent and existing destinations | PASS | PASS |
| Source inode identity and payload | PASS | PASS |
| FreeBSD read-only remount | PASS | PASS |
| Debian xfs_repair -n after FreeBSD | 0 | 0 |
| Linux read-back of all 6,500 original populated files | PASS | PASS |
| Linux read-back of all newly copied/replaced files | PASS | PASS |
| Linux read-write mount and extra file rename | PASS | PASS |
| Debian xfs_repair -n after Linux | 0 | 0 |

The host guest-runner script was edited while both final guests were
finishing; its postprocessing exited with a shell syntax error.
The console logs contain DONE_DEV14 after successful read-only
remount and unmount, followed by clean shutdown. Repair and raw
BMAP audit were subsequently run directly on each offline image.
The final Linux readback and subsequent repair also succeeded.
This harness mishap is not treated as a filesystem failure.

The 14.5 fault variant from just before the reserved empty attribute
fork correction injected a stop immediately after durable commit of
a cross-parent replacement (shortform to Leaf1), before any home
metadata writes. The operation returned EIO and the initial offline
repair reported a dirty log. Linux mounted read-write, replayed it,
verified the replacement payload and that the source name was absent,
unmounted and passed xfs_repair -n. This is one exact recovery case;
not general crash/recovery qualification, nor a final fault build
runtime claim. The final normal modules are included; the fault
build is not distributed as an installable module.

## Reproduction

The test program is `rename.c`; use the matching FreeBSD sysroot and
`tests/legacy/cross-build.sh` for the kernel modules. The program
requires the marker `/XFS_DISPOSABLE_GUEST` and assumes the test
filesystem is mounted at `/mnt`. Do not create the marker on an
ordinary host. Run `rename_test seed` and `rename_test run` under
FreeBSD, then unmount/remount read-only and run `rename_test read`.
For a genuinely fragmented directory, use Linux with the static
Linux build of the same program; run `seed-fragmented` then `extend`,
unmount, and verify BMAP extent count with xfs_db. On copies of the
clean seed image run `run` and `read` under FreeBSD followed by
`read-fragmented` under Linux. Check with xfs_repair -n on the host
only with the image offline. The `fault-prepare`, `fault-rename` and
`fault-read` modes are for a separate disposable fault fixture
and require a fault-injection module and the stopcommit mount option.

No real rsync binary was available in the guest; the test uses the
actual syscalls, not an rsync invocation. Symlink creation, directory
replacement, some large-directory creation and deletion cases, hard
links, special files, non-root write access, unrestricted V4 namespace
mutation, arbitrary allocator layouts, exact Linux parity and complete
crash recovery remain unsupported or unqualified. The V4 dev13 results
are historical; the final dev14 modules were compiled with that code
but the full 20 TB / 20 TiB test was not repeated for this merge.
