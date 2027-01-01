# alpha.0.2-dev14.8: dense Leaf1 reclamation and indexed replacement

**ALPHA. Use only disposable images in isolated test VMs. Never attach a
production volume or the only copy of any data.**

## Baseline and implementation

The verified private dev14.6 archive (SHA-256
`a2ccbefac3734369de9fcffc0dfa6abde075afd50865cbcf2e652062b1b89033`)
is the base. This tree incorporates the independent dev14.7 AG-metadata
RMAP canonicalization changes in rmapag.inc, rmapwrite.inc, rmbranch.inc
and rmpath.inc, plus the following changes.

* Leaf1 deletion of the last live name from a nonzero data page relocates
  an ordinary name from a checked donor page in the same journal
  transaction. Dot and dotdot never move. Donors retain a live entry.
  Hash/address identity, ownership, CRC and free-space summaries are
  checked before staging an edit.
* Optional layout transactions shrink dense Leaf1 data forks from the
  tail. All live names from a tail page must fit into one earlier page.
  Update their exact Leaf1 address records, bests array, inode size and
  extent mapping, and return the physical block and its reverse mapping.
  A tail-only punch avoids creating holes in a dense Leaf1 directory.
  An unsupported optional compaction leaves the namespace intact.
* Indexed rename replacement no longer suppresses last-entry page
  refill. The destination name remains at its original address while the
  source is removed, with ownership and link count handled by the
  existing namespace transaction. The same-parent and cross-parent
  Leaf1 and DA_NODE replacement cases are exercised below.
* These are bounded V5 changes; no new disk format or V4 source changes.
  The native formatter and native repair source/binaries are unchanged.

## Tested matrix

Both normal amd64 modules were rebuilt with strict compiler warnings,
including -Werror and -Wcast-qual, using matching FreeBSD 14.5-RELEASE and
15.2-RELEASE sysroots. Networkless QEMU guests use the real FreeBSD
kernels, upstream rsync 3.4.1 and a Linux-created V5 512 MiB image
(crc=1, rmapbt=1, reflink=0, 4 KiB blocks, four AGs, 512-byte inodes,
64 MiB internal log). Linux native verification uses the Debian kernel;
offline checks use xfsprogs 6.13.0 on Debian 13. See results/ for the
actual serial output, before/after geometry and offline repair logs.

* Seed: two directories of 100 long names with Leaf1 index (0x3df1),
  five data pages and six total allocated blocks. Two additional Leaf1
  directories of 84 names and two DA_NODE directories (0x3ebe) of 504
  names each have an independently confirmed singleton last data page.
* Partial deletion: remove 80 names in ascending order, exercise local
  and cross-parent renames with and without replacement, and target the
  singleton pages with both local and cross-parent replacement in
  Leaf1 and DA_NODE. Verify contents of survivors, missing old names
  and replacement payloads; unmount, remount RO and verify again.
* On both kernels the partially deleted /a/leaf already shrinks from
  20480 bytes / six blocks to 4096 bytes / two blocks. Clean offline
  repair succeeds at this intermediate state.
* Empty both original Leaf1 directories with real rsync --delete and
  verify an empty checksum dry run. Each retains only its first data
  page and Leaf1 index; both images pass repair.
* Repopulate each with 45 long-name files, a hard link and a symbolic
  link using real rsync -avH --delete. Check checksum dry-runs, link
  identity, file data and the earlier singleton replacement cases
  after remount. Both images pass repair.
* Native Linux RO and RW mounts verify the persisted namespace and
  payloads. Create, read and remove a file using Linux; after clean
  unmount, Debian xfs_repair -n passes again on both images.
* The AG record sanitizer probe (ASan and UBSan) passes 400 generated
  maps, including prefix, suffix and interior cuts.

The first Leaf1-only implementation was tested separately during
development; the results in this directory refer to the normal combined
modules, not that preliminary build.

## Reproduction

Follow the isolated VM lab setup in tests/v4trim/lab/env.example. Set
ROOT, WORK, D, BUSYBOX, LINUX_MODULES, LINUX_KERNEL and RSYNC_BUILD to
the prepared sysroots and guest files. Use fresh private directories;
no physical device is accepted by the image driver.

```sh
bash "$ROOT/tests/dev14.2/build.sh"
bash "$ROOT/tests/dev14.8/build.sh"
bash "$ROOT/tests/dev14.8/run-matrix.sh"
```

The runner uses an exact sparse copy for offline repair when the host
workspace requires 4 KiB-aligned direct I/O; the source image is
unmounted and the copy is byte-compared before repair. Set
XFS_OFFLINE_TMPDIR to a suitable private filesystem if needed.

## Remaining scope

Dense Leaf1 tail reclamation is deliberately bounded, does not compact
into multiple destination pages, and does not demote Leaf1 to block or
shortform. Other sparse/fragmented, arbitrary-height directory and
allocation-tree shapes are not universally supported. Open-final-link
unlink and replacement still need a persistent AGI unlinked-inode
lifecycle. Reflink/shared extents, populated extended attributes and
arbitrary journal recovery remain incomplete. The real 20 TB production
volumes and an entire /usr/src rsync on physical hardware have not been
tested with this revision. A clean repair is not proof of general
filesystem safety.

## Previous BMAP retirement regression on the same modules

Independent sparse copies of the original dev14.6 Linux-created seed
were retested on both final dev14.8 modules. The existing
tests/dev14.6/run-retirement.sh driver ran empty, finish, read and
linux-rw. The combined workload retires external BMAP files (including
unwritten extents and link/replacement cases), rejects nonempty
directory replacement, deletes 2400 long names from the two fragmented
directories with real rsync, then removes/replaces the empty BMAP
directories and makes fresh archive and hard-link-preserving copies.
The incremental update and checksum dry-run succeed. After remount
and native Linux RO/RW verification, offline repair is clean again.
Every phase passed on both kernels; see results/bmap-*.

## V4 20 TB addressing regression on the same modules

The original dev14.2 window probe was rebuilt and executed again on
a new Linux-created sparse V4 image of 19,999,995,985,920 bytes, 19 AGs,
268435455 nominal AG size in 4 KiB blocks, 256-byte inodes, ftype=0
and a 64 MiB internal log. Both FreeBSD versions modify and reread the
same high-address file, verify the logical data window after RO
remount, pass Debian repair, and pass native Linux RO verification.
The independent on-disk mapping check reports
PHYSICAL_PASS byte=19791209451553 AG=18 for both modules.
This is a sparse addressing regression, not a 20 TB data transfer
or a test of the actual production volumes.

## Combined RMAP reuse regression on the same modules

The dev14.7 AG RMAP changes were verified byte-identical to the
independently developed source files before building. The
tests/dev14.7/run-rmap.sh workload used a fresh Linux-created V5
seed and the final dev14.8 kernel binaries. Its real rsync creates
block, leaf and node directories, empties and reconstructs the
600-name node, and deletes both Linux-created and FreeBSD-created
indexed trees. Directory moves/replacements and 7135 surviving
entries are checked after remount. Both FreeBSD versions complete
the workload, clean Debian repair, the independent AG RMAP audit
and the counter check (8000 -> 7147 used inodes; 100268 -> 100206
free blocks, delta -62). Native Linux RO and RW verify the final
contents; the last repair and RMAP audit also pass on both. All
four AGs have zero mergeable AG-owner records. See
results/rmap-regression.log and results/dev147-v5-*; those filenames
are the original runner's log names, not an earlier kernel build.
