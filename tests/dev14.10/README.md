# XFS FreeBSD alpha.0.2-dev14.10 — private validation

**Experimental alpha; never attach a production disk or the only copy of any data.**

Baseline: private dev14.9, SHA-256
`d5da00d10a6497a6265472606bbcf267c252ef962289c49055ac0136372f6d3a`.
The baseline archive and internal manifest were checked before changes.
This is the next unique private version; previous source, tests and reports
are retained. The kernel module is native C (`xfs.ko`, VFS/GEOM, no FUSE).
Neither native `newfs_xfs` nor the upstream-derived native `xfs_repair`
was changed. The new normal modules were built against the matching 14.5
and 15.2 kernel source/sysroot; the compiled amd64 modules were then
booted and exercised on those actual FreeBSD kernels in QEMU. This is
cross-build plus runtime qualification, not a claim that the build was
performed inside each FreeBSD guest. Diagnostic fault-injection builds
are separate and never included in `bin/`.

## Changes

The dev14.9 negative control demonstrated that an ordinary deletion of
257 of 260 names from a V4 indexed directory left empty data pages and
an invalid Leaf1 tail, even without open-file retirement or fault
injection. Dev14.10 corrects the empty-page handling instead of trying to
hide it in the journal or in Linux repair.

- Stage a directory's mapping, inode size, allocator changes, stale hash
  entry, and free-space slot in one V4 namespace transaction. Release a
  completely emptied nonzero data block without relocating unrelated
  names; never retire the page containing dot and dotdot.
- Represent a missing Leaf1 data block as `0xffff`; trim and move its
  bests table when the logical tail disappears. Keep the LeafN XD2F
  `nvalid`/`nused` accounting coherent and release a summary when its
  final mapped data block disappears. Reallocate an interior hole before
  growing the logical directory. Preserve bests through format promotion.
- Read staged mapping changes inside a multi-edit namespace transaction.
  Removing source and replacement victim, and reinserting a destination,
  must never use a stale fork. Forget freed buffers rather than journaling
  data or metadata that has already been returned to the allocator.
- The bounded whole-tree encoder covers small BMAP forks; the branch
  editor can cut one block from either edge or the interior of a mapped
  extent. For larger trees, find an adjacent page via the real parent
  path and verify sibling pointers, change parent keys, split a leaf if
  a middle cut adds a record, redistribute or merge underfull pages and
  contract the inode root. Physical accounting includes released BMAP
  metadata. These changes are aimed at directory BMAP; arbitrary deep
  regular-file retirement or DA-tree compaction is not implied.
- Linux can have a single LeafN root (`0xd2ff`) before splitting it into a
  DA node. Handle this valid layout directly and promote it on insertion
  when full. This additional defect was discovered by the new Linux fixture.

Changed production sources: `src/legacy.inc`, `src/v4bmap.inc`,
`src/v4dir.inc`, `src/v4node.inc`, `src/v4namespace.inc`, and new
`src/v4dirpunch.inc` / `src/v4dirbalance.inc`. The new code has comments
about staged mapping lifetime, hole encoding, sibling and key validation,
and physical retirement accounting. No format feature bits were added.

## Validation design

All disks are newly generated disposable regular sparse image files.
FreeBSD guests see only a virtual disk; Linux is Debian 13 (kernel and
xfsprogs from the prepared private environment). Offline checks are
`xfs_repair -n` on an unmounted image, never `-L` or a repair invocation
that writes. Where required by the host image alignment, a sparse exact
copy of the unmounted image is checked and compared with its original.
The actual upstream rsync 3.4.1 binaries are used inside both FreeBSD
guests, not pax or an imitation. No performance benchmark.

New fixtures:

1. Exact dev14.9 reproducer with only ordinary unlinks; each normal module
   must complete and yield repair exit status zero.
2. Two Linux-created 1 GiB V4 DIR2 image profiles: 4 KiB blocks, 512-byte
   sectors; 256-byte inodes with `ftype=0` and 512-byte inodes with
   `ftype=1`. Each has directories of 100, 600, and 6,500 files with
   180-byte names, plus two 85-file Leaf1 directories and two 505-file
   single-LeafN roots. Remove 63, 315, and 210 interior names, do same-
   and cross-parent replacing renames on singleton last pages, refill
   the holes, add 20 names to force LeafN root promotion, and use real
   `rsync -avH --delete` to replace the first two trees with 45 files,
   one hard link and one symlink each. Check checksum dry-runs, every
   expected name and payload, readdir counts, link identity, RO remount,
   Linux RO and Linux RW. Check allocation counters, fork geometry and
   offline repair at every phase. Retain the intermediate geometry and
   st_blocks evidence; st_blocks is in 512-byte units.
3. Independent Linux-created 1 GiB V4 image with 30,615 files, 250-byte
   names and a 2,108-extent BMAP fork with a two-level inode root, nine
   external leaf pages and one internal page. Its 2,041 data pages span
   two XD2F free-space summary groups. Select real page/name groups by
   auditing the disk, not assuming allocation order. Remove the last 15
   names in summary group 1; remove 1,125 names to underfill the right
   edge of the BMAP and fuse it into its left peer; remove 3,825 names
   from the first two leaves to exercise the other edge, redistribution,
   fusion and root contraction. After each phase verify all retained
   payloads and all selected absent names following a RO remount; run
   the independent metadata auditor and offline repair. Finally Linux
   RW verifies every retained payload and tests a new write. The audit
   checks all BMAP sibling links and key ordering, inode block and
   extent counts, data logical end, summary coverage and free-space
   accounting rather than just syscall return values.
4. Independent diagnostic stops after durable namespace COMMIT and
   before home write on the Leaf1 and single-LeafN rename replacement.
   Compare the before and dirty home-metadata audit, demand the expected
   nonzero dirty-log repair status, mount RW with Linux for replay,
   verify the new destination data and absence of the old source, and
   check that exactly one data page and one logical tail page are gone.
   These qualify *Linux replay* of these journal transactions, not
   arbitrary native recovery.

5. New independent replicas of both V4 DIR2 geometries leave a single
   live name in an interior data page and a singleton tail page, then
   perform same-parent replacement and a cross-parent replacement of
   that singleton. Verify both parents and all retained contents after
   FreeBSD RO remount and Linux RW; require clean offline repair.
6. In fresh copies of the 30,615-name image, remove the last 15 names
   and the second XD2F summary, then recreate the exact 15 files. The
   logical EOF must grow 4 KiB again and at least two mapped blocks
   must be allocated. Check every payload on FreeBSD and Linux, and
   audit that the second summary group is back.


Regression matrix includes the V4 20 decimal TB and 20 binary TiB
geometries (19 and 32 AGs, actual writes in the last AG and over the
16 TiB boundary); native V5 creation of a 20 TiB + 32 MiB image with
81 AGs, 55 payloads in 55 AGs including the short last AG; persistent
open-file orphan chains, real rsync replacing/deleting open destinations,
high inode and external BMAP retirement, and V5 directory reclaim tests.
The interrupted rsync matrix uses V4 20 TB, V4 20 TiB and V5 Linux seeds,
with an actual interrupted transfer, persisted partial file, resume,
incremental checksum comparison, sparse allocation, deletion and Linux
RW verification. The interrupted-transfer probe uses an 8 MiB dense
file and a sparse file of roughly 68 MiB apparent size; the multi-terabyte
geometry does not mean terabytes of payload were copied. The following table is generated from current-revision
saved evidence; historical transcripts are not included in its totals.

| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |
|---|---|---|
| V4 exact dev14.9 directory deletion counterexample (257 unlinks) | PASS | PASS |
| V4 256-byte inode: Leaf1, LeafN and BMAP partial deletion and replacement | PASS | PASS |
| V4 256-byte inode: sparse slot reuse and root LeafN promotion | PASS | PASS |
| V4 256-byte inode: real rsync, remount and Linux RW | PASS | PASS |
| V4 256-byte inode: same/cross-parent replacement of singleton pages | PASS | PASS |
| V4 512-byte inode: Leaf1, LeafN and BMAP partial deletion and replacement | PASS | PASS |
| V4 512-byte inode: sparse slot reuse and root LeafN promotion | PASS | PASS |
| V4 512-byte inode: real rsync, remount and Linux RW | PASS | PASS |
| V4 512-byte inode: same/cross-parent replacement of singleton pages | PASS | PASS |
| V4 depth-two BMAP: retire last data page and XD2F summary | PASS | PASS |
| V4 depth-two BMAP: merge right-edge leaf into left neighbor | PASS | PASS |
| V4 BMAP: left-edge redistribution, merge and inode-root contraction | PASS | PASS |
| V4 large Linux-created DIR2: final Linux RW and complete payload check | PASS | PASS |
| V4 XD2F reallocation and complete Linux RW verification | PASS | PASS |
| V4 leaf indexed replacement: Linux replay after durable COMMIT (diagnostic) | PASS | PASS |
| V4 node indexed replacement: Linux replay after durable COMMIT (diagnostic) | PASS | PASS |
| V4 same-bucket chain, mmap, metadata and cross-directory rename | PASS | PASS |
| V4 Linux replay after insertion COMMIT (diagnostic) | PASS | PASS |
| V4 post-home power loss, RW refusal and Linux cleanup | PASS | PASS |
| V4 Linux replay of middle-chain retirement (diagnostic) | PASS | PASS |
| V4 POSIX open unlink and replacement regression | PASS | PASS |
| V4 real rsync replacing/deleting open destinations | PASS | PASS |
| V5 same-bucket chain, mmap, metadata and cross-directory rename | PASS | PASS |
| V5 Linux replay after insertion COMMIT (diagnostic) | PASS | PASS |
| V5 post-home power loss, RW refusal and Linux cleanup | PASS | PASS |
| V5 Linux replay of middle-chain retirement (diagnostic) | PASS | PASS |
| V5 POSIX open unlink and replacement regression | PASS | PASS |
| V5 real rsync replacing/deleting open destinations | PASS | PASS |
| V4 20tb high-inode open BMAP retirement | PASS | PASS |
| V4 20tb file operations across BMAP and physical boundary | PASS | PASS |
| V4 20tib high-inode open BMAP retirement | PASS | PASS |
| V4 20tib file operations across BMAP and physical boundary | PASS | PASS |
| V5 open Linux-created 64/520-extent BMAP retirement | PASS | PASS |
| V5 native 20 TiB + 32 MiB formatter and multi-AG file operations | PASS | PASS |
| Real rsync interrupted/sparse/incremental/delete 20tb | PASS | PASS |
| Real rsync interrupted/sparse/incremental/delete 20tib | PASS | PASS |
| Real rsync interrupted/sparse/incremental/delete v5 | PASS | PASS |
| V5 closed BMAP retirement, large indexed directories and rsync | PASS | PASS |
| V5 dense Leaf1 reclamation, indexed replacement and rsync reuse | PASS | PASS |

Clean offline repair transcripts (including fresh seeds): **143**. Expected dirty-log refusals: **16**.

## Allocation and geometry evidence

The new V4 depth-two BMAP series begins with the Linux seed. The rows
below are filesystem blocks (4,096 bytes), not a speed benchmark. The
first-phase and last-phase target manifests are retained alongside the
independent audit transcripts. The corresponding 14.5 and 15.2
physical BMAP audits are byte-identical at each phase, including the
final Linux RW mount.

| State | Names retained | Mapped data pages | BMAP extents | BMAP metadata pages | Total directory blocks | Inode BMAP depth | XD2F groups |
|---|---:|---:|---:|---:|---:|---:|---|
| Linux seed | 30,615 | 2,041 | 2,108 | 10 | 2,118 | 2 | 0, 1 |
| Tail deletion | 30,600 | 2,040 | 2,106 | 10 | 2,116 | 2 | 0 |
| Right-edge merge | 29,475 | 1,965 | 2,031 | 9 | 2,040 | 2 | 0 |
| Left-edge merge/root contraction | 25,650 | 1,710 | 1,776 | 7 | 1,783 | 1 | 0 |

The original physical directory footprint fell by 335 blocks, of
which 331 were data pages, one was the second XD2F summary, and three
were external BMAP metadata pages. The logical directory end fell from
2,041 to 2,040 data-block slots; interior holes do not renumber the
remaining names. This is data and BMAP reclamation, not full DA index
node retirement. Separate refill images return from 2,116 to 2,118
allocated blocks and from one to two XD2F groups, matching the original
2,108 records, 2,041 data pages and 10 BMAP metadata pages. Both kernels
verify all 30,615 original payloads after FreeBSD and Linux remount. Raw
audit transcripts, not a Linux estimate, establish
these values. The large-image regression logs record:

| Geometry | AG count | AG exercised | Sample byte with physical write beyond 16 TiB |
|---|---:|---:|---:|
| V4 19,999,995,985,920 bytes, 256-byte inodes, ftype 0 | 19 | 18 | 19,791,209,451,553 |
| V4 21,990,232,555,520 bytes, 512-byte inodes, ftype 1 | 32 | 31 | 21,303,038,029,857 |
| Native V5 21,990,266,109,952 bytes, 512-byte inodes | 81 | 80 | 21,990,232,604,672 |

For the smaller indexed fixtures, independent allocation observations
on both FreeBSD kernels match within each inode-size profile. The
following `st_blocks` values are in 512-byte units:

| Directory | Seed | After partial deletion, 256-byte inodes | After partial deletion, 512-byte inodes | After refilling |
|---|---:|---:|---:|---:|
| 100 names / Leaf1 | 48 | 24 | 24 | 48 |
| 600 names / node | 272 | 152 | 144 | 272 |
| 6,500 names / BMAP | 2,648 | 2,568 | 2,568 | 2,648 |

Refill restored the allocation without growing the logical end in these
three directories. The seed `xfs_db` report identifies the independent
505-name root as `0xd2ff` and the post-refill BMAP report maps DA addresses
8,388,608 through 8,388,610 (one DA root and two leaves, checked by repair).
The 256-byte inode double-singleton rename fixtures reduced the Leaf1
footprint from 48 to 40 and the LeafN footprint from 224 to 216 in
512-byte units; the corresponding 512-byte results are retained in the
new logs. These are allocation counts rather than performance metrics.

The sampled physical addresses are measured by `xfs_db` on unmounted
images. The native V5 test checks 55 payloads in 55 distinct AGs,
including the final short one. Neither size nor address measurement
is a stress qualification of a fully populated production filesystem.

## Reproduction and evidence

Use `tests/v4trim/lab/env.example` to configure the prepared private
sysroots and tools. Set ROOT, WORK, D, BUSYBOX, LINUX_MODULES,
LINUX_KERNEL and RSYNC_BUILD. Use a fresh sparse-capable workspace;
never substitute a disk device for an image. First build both normal
modules and probes (`tests/dev14.2/build.sh`, `tests/dev14.6/build.sh`,
`tests/dev14.7/build.sh`, `tests/dev14.8/build.sh`,
`tests/dev14.9/build.sh`, `tests/dev14.9/build-rsync-open.sh`,
`tests/dev14.10/build.sh`, `tests/dev14.10/build-deep.sh`,
`tests/dev14.10/build-dir2fault.sh`,
`tests/dev14.10/build-dir2-double-rename.sh`,
`tests/dev14.10/build-deep-refill.sh`). Separately build the diagnostic
modules for each kernel (`tests/dev14.5/build-fault.sh` and
`tests/dev14.9/build-retirement-fault.sh`). The private image work
directory needs symlinks to `window-*`, `fault-*`,
`retirement-fault-*` and required compiled `*-linux` programs. The
normal modules used by these scripts are the exact packaged binaries.

Run `tests/dev14.10/run-dir2-matrix.sh` to recreate both Linux seeds and
all independent phase images. With that matrix's `v4-256.img` seed,
run `tests/dev14.10/run-dir2fault.sh VERSION MODE v4-256.img` for both
kernels and `leaf` / `node`. In a separate fresh directory, run
`tests/dev14.10/run-deep.sh seed deep-seed.img`, then
`tests/dev14.10/run-deep-matrix.sh` for both kernels. Run the prior
`tests/dev14.9/run-v4-directory-reproducer.sh VERSION LABEL MODULE`
with the normal binary from each kernel. With the original `v4-256.img`
and `v4-512.img` seeds, run `tests/dev14.10/run-dir2-double-matrix.sh`;
with `deep-seed.img`, run `tests/dev14.10/run-deep-refill-matrix.sh`. Run
`tests/dev14.10/run-large-regressions.sh` for the large file and native
V5 checks. The remaining inherited regression runners are described
in `tests/dev14.9/README.md` and the respective earlier reports.

Current textual evidence lives under `tests/dev14.10/results/` and is
separated by test family. `check-results.py` rechecks the markers,
repair transcripts and metadata audit from these tests. `results/build`
holds the module hashes, build and run logs. `results/exploratory`
contains the intermediate candidate which correctly reclaimed partial
V4 data pages but returned EOPNOTSUPP on the Linux single-LeafN root at
rename. The final candidate recognizes the layout; this initial result
is not counted as a final pass. Full earlier source and test history,
including the dev14.9 negative controls, is preserved separately.

## Remaining limits and safety

This version is **not unrestricted Linux write compatibility**. The
new V4 BMAP logic can walk across ancestor paths, but the new deep
fixture has one external internal parent, not arbitrarily many internal
levels or a demonstrated cross-parent merge. It does not recursively
compact or retire the V4 DA hash index itself. Large final directory
retirement, general multi-block directory geometries, full deep
free-space, RMAP, INOBT and FINOBT mutation, full shared extent support,
quotas, sparse inode chunks, concurrent mutation workloads and many
other combinations remain unqualified. The V4 transaction remains
bounded to 48 buffer items (about 200 KiB of payload) and earlier V5
transaction limits remain. A returned unsupported error is not proof
that all valid Linux layouts work.

Native recovery of arbitrary Linux and FreeBSD journals—including
outstanding deferred operations, cancellations and pre-existing AGI
orphan chains—remains incomplete. The module refuses a pre-existing
nonempty chain for RW mounting; Linux recovery of a tested transaction
is not native FreeBSD recovery. Open nonregular inodes and some deep
regular-file retirement layouts still have limitations; non-root writes
and heavily populated attribute forks are not universally supported.
The 20 TB and 20 TiB fixtures exercise genuine geometry and physical
addresses, but not the user's 84–109 million live inodes, fully
populated allocation trees, the highly fragmented almost-full last AG
(the production sample has only two contiguous free blocks), or a mirror
of the exact 2,038 MiB internal log. All historic and new tests are alpha qualification, not a safety
guarantee. No real disks were accessed and there was no GitHub write
or public distribution.
