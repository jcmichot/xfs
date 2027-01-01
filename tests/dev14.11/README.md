# XFS FreeBSD alpha.0.2-dev14.11 — validation report

**ALPHA: DO NOT MOUNT PRODUCTION FILESYSTEMS. NO DATA-INTEGRITY OR
RECOVERY GUARANTEE.** Every filesystem modified in this work was an
independent disposable regular sparse image, mounted only in an
isolated QEMU guest. The user's physical disks were never attached.
There was no GitHub write, publication, or performance benchmark.

## Base and build

The private, previously delivered dev14.10 archive was checked against
SHA-256 `5c1e4b5a2d7ca66b1ef8d73b96867d61306b8f01f5f9588b2ecdca7f09b15282`;
all 4,911 files in its internal manifest were checked before editing.
The dev14.10 evidence is retained unmodified. Its 39 accepted scenarios
per kernel and 143 clean repair transcripts are historical evidence, not
included in the current-run counts below.

The two new **normal** amd64 kernel modules were cross-compiled against
the respective FreeBSD 14.5 and 15.2 kernel source/headers and userland
sysroots with Clang 19. They were then loaded and exercised in actual
FreeBSD 14.5-RELEASE and 15.2-RELEASE guests. This does not claim a native
compiler run inside each guest. The normal modules in the archive are
the exact binaries used by the normal tests; the diagnostic stopcommit
modules were built separately and are not shipped. The native formatter
and repair utility sources and existing binaries are unchanged.
Debian 13.7 (trixie), xfsprogs 6.13.0 and the Linux
6.12.117+deb13-cloud-amd64 guest were used for Linux mounts, Linux log
replay, and offline `xfs_repair -n`. The real upstream FreeBSD rsync
binaries identify themselves as 3.4.1, not a simulated rsync.

## Production changes

The changes are confined to the legacy (V4) indexed namespace editor
and the new readable `src/v4dajoin.inc`. The V5 mutation paths, native
formatter and repair engine are not changed.

* Keep the actual DA parent/slot path during a deletion; if equal hashes
  span siblings, follow the next parent path rather than trusting a
  standalone next-page pointer.
* Find neighbors at each affected level by ascending to the first
  adjacent subtree and descending its opposite edge. Validate both
  links, child pointers, depth, keys and stale-record counters before
  mutating a page.
* Compact live hash entries in the surviving LeafN or internal node.
  Prefer merging under-half-full pages when the survivor would not
  exceed 75% capacity; an all-stale leaf may be removed next to a full
  sibling. Reconnect both sides and update exact high keys up to the
  root, including across different parents.
* Remove the retired child's parent slot, return its physical block
  through the existing staged BMAP/allocator operation and recursively
  consider the parent. Copy a sole remaining child into the fixed root
  address and retire the original child's allocation.
* Convert a small LeafN root to Leaf1 when all live entries and the
  complete bests table fit. Change the private transaction's buffer
  type to match the new on-disk magic, release the obsolete XD2F
  summary, and keep every live data address unchanged.
* The complete set of DA edits, directory mapping changes, free-space
  updates and inode updates is still one namespace journal transaction.
  The bounded V4 journal budget is deliberately retained; optional
  merges can be skipped before mutation when staging space is scarce.

## Current qualification

PASS requires the expected FreeBSD guest markers, the relevant Linux
readback and/or RW/replay markers, and all required clean offline
repair transcripts. A missing phase is NOT QUALIFIED; earlier reports
are not silently substituted for current-run tests.
| Complete current-run scenario | FreeBSD 14.5 | FreeBSD 15.2 |
|---|:---:|:---:|
| V4 empty LeafN across different parents (280,000 entries) | PASS | PASS |
| V4 live LeafN entries moved across different parents, opposite direction | PASS | PASS |
| V4 recursive internal join, two-level root contracts to one | PASS | PASS |
| V4 join and conversion to Leaf1, Linux replays durable COMMIT | PASS | PASS |
| V4 recursive internal join, Linux replays durable COMMIT | PASS | PASS |
| V4 DIR2 256-byte inodes: partial deletion, refill, real rsync --delete | PASS | PASS |
| V4 DIR2 256-byte inodes: both data pages retired during rename replacement | PASS | PASS |
| V4 DIR2 512-byte inodes: partial deletion, refill, real rsync --delete | PASS | PASS |
| V4 DIR2 512-byte inodes: both data pages retired during rename replacement | PASS | PASS |
| V4 6,500-name BMAP directory: rsync empties, final rmdir, space reused | PASS | PASS |
| V4 Linux 30,615-name fragmented deep BMAP: tail/interval/pair cuts | PASS | PASS |
| V4 20tb: physical last AG, high inode, BMAP-boundary writes | PASS | PASS |
| V4 20tib: physical last AG, high inode, BMAP-boundary writes | PASS | PASS |
| V4 20tb: high inode and open BMAP final retirement | PASS | PASS |
| V4 20tib: high inode and open BMAP final retirement | PASS | PASS |
| V5 open Linux-created 64/520-extent BMAP final retirement | PASS | PASS |
| V5 native 20 TiB + 32 MiB formatter; multi-AG file operations | PASS | PASS |
| V5 closed BMAP retirement, large indexed directories, real rsync | PASS | PASS |
| Real rsync interrupted/sparse/incremental/delete 20tb | PASS | PASS |
| Real rsync interrupted/sparse/incremental/delete 20tib | PASS | PASS |
| Real rsync interrupted/sparse/incremental/delete v5 | PASS | PASS |
| V4 open last-link removal and replacement | PASS | PASS |
| V4 actual rsync open replacement/delete | PASS | PASS |
| V4 same-bucket AGI chain, mmap and cross-directory rename | PASS | PASS |
| V5 open last-link removal and replacement | PASS | PASS |
| V5 actual rsync open replacement/delete | PASS | PASS |
| V5 same-bucket AGI chain, mmap and cross-directory rename | PASS | PASS |

**Complete accepted scenarios:** 14.5: 27/27; 15.2: 27/27. Missing phases are not counted.

**Debian 13 offline checks:** 134 clean repair transcripts; 4 deliberately dirty journal transcripts; 0 other/non-clean transcripts.

## New structural tests

### DA leaves under different parents

Linux formatted a 1 GiB V4 image with 256-byte inodes, 4 KiB
blocks, 512-byte sectors, ftype=0, 4 AGs and a 64 MiB internal log.
The Linux kernel created 280,000 unique empty files in one directory,
with 20-byte names. The independent auditor found a two-level DA root,
two external internal nodes with 400 and 407 child pointers, 807
LeafN pages, two XD2F summaries and a separate depth-two BMAP
(2,154 extent records and ten external BMAP metadata pages).
The auditor checks all mapped directory data records, address/hash
pairs, sorted keys, exact parent high keys, reachability and
reciprocal links at every DA level. It also checks BMAP ownership,
the number of allocated blocks and summary contents independently
of the driver.

The following operations were performed on independent copies of this
Linux-created image using both normal FreeBSD modules:

* Remove 508 names from the last leaf of one internal parent. Its
  next leaf belongs to a different parent. The empty page was
  retired; its peer with 472 live entries survived. The index
  changed from 810 to 809 pages, with physical block 10487 returned.
  The superblock free-inode count increased by 508 and the free-block
  count by one (225195 to 225196).
* On a second independent copy, exercise the opposite direction
  with **live entries**. Thin the left peer to 280 records, remove
  enough names from the right leaf to leave 102 live records, then
  merge those 102 records into the left peer. The receiving page,
  under the other parent, has 382 live entries and its high key
  increases. The old right leaf at physical block 47 is retired.
  A total of 598 files is removed. In both tests the normal module
  unmounted, remounted read-only, enumerated every surviving name
  exactly once, checked all absent names and a deterministic sample
  of ordinary empty-file metadata. Linux then mounted RW, repeated
  verification, created and removed an independent file, unmounted
  and passed the independent full DA/BMAP audit and xfs_repair -n.

### Recursive internal join and fixed-root reduction

The Linux kernel itself removed 147,973 names from selected
contiguous leaf ranges on a separate copy of the large seed. The
resulting directory contained 132,027 ordinary files and a two-level
root with two internal nodes (192 and 199 children, 391 leaves).
Each normal FreeBSD module then removed 2,608 names chosen from
ten low-occupancy leaves. The root contracted from two levels to one,
retiring ten leaf pages and both old internal pages; the fixed root
now points directly to 381 surviving LeafN pages. Directory allocation
fell by 96 units of 512 bytes, i.e. 12 physical 4 KiB pages.
129,419 files survived; FreeBSD verified the entire enumeration,
every removed name and sampled surviving metadata after read-only
remount. Linux RW verification and the complete offline audit
confirmed the reduced tree.

### Durable log replay of the root-to-Leaf1 conversion

The separate 600-file, 180-byte-name Linux DIR2 Node fixture has
two leaf children. Each normal module removed 219 selected names,
leaving 383 total live entries including dot and dotdot. On the
next unlink, the diagnostic module deliberately returned EIO after
durable journal COMMIT and before home-page installation. The
before and dirty independent DA/BMAP audits and superblock counters
are byte-identical; Debian repair correctly refused the dirty log.
Linux actually reported starting recovery and replayed the transaction.
The audit after Linux RW and clean repair shows a Leaf1 root
(`0xd2f1`) containing 382 live entries, no XD2F summary, and no
external DA children. Both child allocations and the summary were
returned; free blocks increased by four including the removed
regular file's one data block. All remaining one-byte payloads and
the absence of every selected name were verified. AGI heads were
empty. This is Linux recovery of a FreeBSD transaction, **not**
native FreeBSD recovery.

### Preparation and interruption of a recursive internal join

The initial 391-leaf Linux-compacted fixture provides another
journal-replay boundary. An exploratory Linux-only preparation
removed eight more leaves and collapsed its root at 383 leaves,
one leaf earlier than this alpha's join preference. This is
a clean Linux result and not a failure of FreeBSD. For the actual
fault test, the normal FreeBSD 14.5 module prepared an independent
copy by removing the same 2,081 names. It retained 383 leaves
under two internal parents (184 + 199 children), audited with
clean offline repair. A further deterministic 130-name cut is
selected such that only its final unlink reaches the internal-join
threshold. The normal module first removes 129 of those names;
the diagnostic module then stops the last unlink at COMMIT.
Both diagnostic modules passed this complete replay: the before
and dirty home-page audits and counters match exactly, Linux
reported actual recovery, and the Linux verifier restored all
remaining names and confirmed every removed name. Both old
external internal pages and one leaf were physically retired;
the fixed root is at one level with 382 children. The free-block
counter increased by three (225620 to 225623), and the free-inode
counter increased by one. AGI heads and final repair were clean.

## Regression scope

The stage results, exact geometry, binary hashes and serial evidence
are in the current `results/` directory. Old test directories and
reports remain included; the table above counts only scenarios
actually completed with the current normal or diagnostic modules.
The large geometry regressions use genuine sparse 20 TB and 20 TiB
images, including physical bytes 19,791,209,451,553 in AG18 and
21,303,038,029,857 in AG31. The V5 native formatter/operation
regression uses 20 TiB + 32 MiB, 81 AGs, and validates 55 payloads
in 55 allocation groups. These are geometry and content tests,
not a simulation of a fully populated production volume.

### Real rsync and final removal of an indexed BMAP directory

The independent Linux-created 6,500-file V4 fixture uses 180-byte
names and 256-byte inodes. The unchanged seed has 310 data pages,
101 BMAP extent records, one external BMAP page, 18 LeafN pages, an
internal DA root and an XD2F summary, for 331 allocated filesystem
blocks. The guest runs actual rsync 3.4.1 `-av --delete` from an
empty directory to this populated destination, checks a checksum
dry-run has no remaining work, and verifies that the surviving
empty directory contains no ordinary names. The compacted directory
has size 4 KiB and allocated space of two 4 KiB pages (the remaining
data and hash-index pages, not shortform). The guest removes the
directory itself with rmdir, creates 100 new files in a different
directory and verifies their payloads plus all 600 untouched
neighboring directory entries. The required final checks are
read-only remount, Linux RW content verification, offline repair,
superblock counters and empty AGI heads. Both kernel runs passed all of these checks. In both results,
the free-block counter increased from 236393 to 243110 despite the
100 newly allocated files and the additional inode chunk; the Linux
RW remount preserves these counters exactly.

### Evidence notes

An initial pair of directory regression boots could not execute
the guest C probe because the ISO stored a symlink rather than the
regular executable. Those boots are retained under
`results/exploratory/initial-iso` and excluded from qualification.
The final directory matrix used the exact same normal module with
regular executable copies in the ISO. One recursive test runner
was interrupted by an edit to the shell harness after FreeBSD 15.2
had finished its test and clean repair; the untouched resulting
image was independently audited and then successfully verified in
Linux RW without repeating or altering the FreeBSD mutation.
Both exploratory harness issues are distinct from filesystem
failures. The exploratory Linux-only preparation for the recursive
COMMIT test is recorded separately in the wide test logs.

## How to reproduce

Prepare the private FreeBSD sysroots, compiler, Debian kernel and XFS
modules, BusyBox and real FreeBSD rsync binaries described in
`tests/v4trim/lab/env.example`. Set ROOT, WORK, D, BUSYBOX,
LINUX_MODULES, LINUX_KERNEL and RSYNC_BUILD. Only use fresh,
regular disposable sparse images in a private working directory.
Build both normal modules with `tests/dev14.2/build.sh`, then build
the new probes with `tests/dev14.11/build.sh`. Build diagnostic
modules separately by running `tests/dev14.5/build-fault.sh` for
each version with separate WORK directories. The guest runners expect
the normal builds under `window-14.5` and `window-15.2`, the
diagnostic builds under `fault-14.5` and `fault-15.2` and the
required Linux probes in the work directory.

* `tests/dev14.11/run-da-matrix.sh` creates the wide Linux seed,
  tests both cross-parent directions and performs the Linux-only
  compaction and recursive normal-module test.
* `tests/dev14.11/run-recursive-fault-matrix.sh` uses that compact
  seed for the recursive COMMIT interruption test. The additional
  preparation is deliberately done with the normal FreeBSD module
  to retain the required two-level tree precisely one leaf above
  the threshold.
* Create the V4 256-byte-inode seed using
  `tests/dev14.10/run-dir2.sh seed v4-256.img v4-256`.
  Run `tests/dev14.11/run-root-matrix.sh` for the diagnostic
  root-to-Leaf1 conversions.
* For the real 6,500-name BMAP directory emptying and retirement
  probe, run `tests/dev14.11/run-empty-matrix.sh` with that
  original seed. The full runner is bounded
  to regular, non-symlink disk images. The separate before/after
  counters and AGI audit accompany the current test logs.
* The previous regression scripts are described in the dev14.10 and
  dev14.9 reports. The source of each guest probe is included. The
  current evidence checker `tests/dev14.11/check-results.py`
  regenerates the qualification matrix from saved transcripts.

## Remaining compatibility and safety

This is **not** unrestricted Linux read-write compatibility.
The new V4 DA code handles verified parent paths and the tested
two-level tree, not every possible depth, geometry or combination.
The equal-hash path walk is bounded by the staging budget; very large
synthetic same-hash collision chains have not been independently
qualified in this run.
The last Leaf1-to-block/shortform conversion, universal deep regular
file and directory retirement, complete deep free-space, RMAP, INOBT
and FINOBT mutation, full shared extent/reflink support, quota support,
sparse inode chunks, arbitrary feature combinations and concurrent
mutation workloads have not been comprehensively qualified. The V4
journal is still bounded to 48 buffer items (about 200 KiB of payload),
and earlier V5 transaction limits remain. Supported requests can still
return an unsupported error under another layout or budget.

Native recovery of arbitrary Linux and FreeBSD journals, including
outstanding deferred operations, cancellations and pre-existing AGI
orphan chains, remains incomplete. The driver deliberately refuses
RW mounting of a pre-existing nonempty orphan chain. The Linux replay
test does not waive this restriction. Open nonregular inodes,
non-root writes and heavily populated attribute forks remain limited.

The user's production V4 volumes contain 84–109 million live inodes
and very deep allocation trees, including a highly fragmented almost
full last allocation group, where the longest free extent is only two
blocks. The large-volume geometry and prior million-name tests do not
establish safety of those particular volumes. The current wide fixture
contains 280,000 names and uses 256-byte V4 inodes; the separate V4
256/512-byte directory and file tests cover the supported other
geometry. No real disks were accessed, no GitHub writes were made, no
performance comparison was run, and there is no guarantee against
data loss. Use only disposable test images.
