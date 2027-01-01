# XFS FreeBSD alpha-0.3 validation

Release date: 2 January 2027. Development fixture: dev14.12.

**ALPHA ONLY. No production use; no guarantee against corruption or data
loss.** This report describes disposable virtual disks and regular sparse
images. No physical or production disks were connected.

Starting point: the verified private alpha.0.2-dev14.11 archive with
SHA-256 `b80fd3f34a65aa660ac8402e9873ad326977344e0664e97c4dd3306af0961b1d`.
The integrity manifest was checked before editing. The archive retains
all earlier test source and evidence; operations not rerun here are
inherited coverage, not new release qualification.

## New changes

1. **V4 reverse small-directory transitions.** After a successful
   namespace removal, validate the exact mapping and complete live hash
   index against data records. Return the Leaf1 index block when the
   entries fit in the data page; pack shortform records with preserved
   data offsets and correctly selected inode-field width when the
   data fork permits. The data and index blocks are returned through the
   V4 allocator in the same optional compaction transaction. Refuse an
   unverifiable layout rather than write partially prepared metadata.
2. **V5 DA joins.** Stage verified ancestor paths and adjacent sibling
   paths, including different parents, compact stale hash entries and
   update reciprocal links and high keys. Punch the retired directory
   mapping in the same layout transaction. Re-descend after each
   successful commit, merge underfull internal parents, collapse a
   one-child root and convert the last dense LeafN root to Leaf1 with
   summary reclamation where supported.
3. **V5 allocation leaf capacity.** The 4 KiB CRC-enabled BNOBT/CNTBT
   leaf has 505 physical eight-byte records after its 56-byte header.
   Replace the previous 121-record software limit with the full leaf
   capacity, keep staging and length-sorted comparisons off the kernel
   stack, and cap journal prefixes at one filesystem block. The
   insertion scratchpad has one extra slot for coalescing; a split
   requirement exceeding the leaf capacity is refused before writing
   home metadata. This does not implement V5 allocation-tree promotion.
4. **Fault isolation.** The directory-join stop options are supplied as a
   diagnostic-only source patch, not compiled into the released module.
   The final unpatched sources were rebuilt and produced byte-identical
   binaries to the normal modules used for release testing.

The formatter, native GEOM repair engine, and its bundled binaries are
unchanged from the verified base. The kernel module, source tree, build
recipes and documentation are included. The exact qualification table
below is generated from retained serial, audit and repair transcripts.

## Test qualification

The normal module was cross-built with Clang 19 / LLD against the
matching FreeBSD 14.5 and 15.2 kernel sources/sysroots, then booted and
executed under the corresponding native GENERIC kernels in QEMU TCG.
This is not a claim that `make` was run natively on physical FreeBSD
hardware in this cycle. Earlier native tool/installation results are
preserved. Linux is the Debian 13 guest and offline xfsprogs tools.
No performance benchmarks were run.

### Packaged normal modules

| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |
|---|:---:|:---:|
| V4 small Leaf1/block/shortform, regrowth and final empty | PASS | PASS |
| V5 cross-parent live leaf merge, left | PASS | PASS |
| V5 cross-parent live leaf merge, right | PASS | PASS |
| V5 recursive join, 390 to 370 leaves; both old parents retired | PASS | PASS |
| V5 dense root contraction to Leaf1, including summary | PASS | PASS |
| V4 20tb: physical final AG, high inode, BMAP-boundary writes | PASS | PASS |
| V4 20tib: physical final AG, high inode, BMAP-boundary writes | PASS | PASS |
| V5 native 20 TiB + 32 MiB, 55-AG file operations | PASS | PASS |
| Real rsync 3.4.1 interrupted/sparse/incremental/delete 20tb | PASS | PASS |
| Real rsync 3.4.1 interrupted/sparse/incremental/delete 20tib | PASS | PASS |
| Real rsync 3.4.1 interrupted/sparse/incremental/delete v5 | PASS | PASS |

Complete scenarios: 11/11 and 11/11.

### Earlier normal modules in this development (identical V4 edits)

| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |
|---|:---:|:---:|
| V4 20tb: full format-shrink cycle (before V5-only capacity change) | PASS | PASS |
| V4 20tib: full format-shrink cycle (before V5-only capacity change) | PASS | PASS |

Complete scenarios: 2/2 and 2/2.

### Explicit diagnostic modules, not distributed as normal modules

| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |
|---|:---:|:---:|
| Cross-parent DA join: Linux replay after durable COMMIT | PASS | PASS |
| Cross-parent DA join: Linux replay after five partial home writes | PASS | PASS |

Complete scenarios: 2/2 and 2/2.

### Host-only capacity boundary
PASS

### Offline checks retained in this run
136 clean transcripts, 4 deliberately dirty pre-replay transcripts, 4 other/non-clean transcripts (including exploratory runs).
- Exploratory/unqualified: `shrinklarge/20tb-14.5-block.repair.exploratory`
- Exploratory/unqualified: `shrinklarge/20tb-15.2-block.repair.exploratory`
- Exploratory/unqualified: `shrinklarge/20tb.img-seed.repair.exploratory`
- Exploratory/unqualified: `shrinklarge/20tib.img-seed.repair.exploratory`

## Details of the new directory and allocator tests

### V4 small directory transitions

The Linux seed creates 180 distinct regular files with long names and
distinct contents. FreeBSD deletes down to 32 entries (one data block),
one entry (shortform, zero external blocks), regrows to 180 entries, and
empties the directory (shortform, zero external blocks). The probe
checks exact names, every payload, absence of removed names, and
`st_blocks` after read-only remounts. The independent `xfs_db` reports
check fork format, extent count, size and allocated blocks. Linux RW
verification performs a new write, reads it back and removes it;
`xfs_repair -n` follows unmount.

The full cycle ran on the 20 TB and 20 TiB V4 profiles before the
subsequent V5-only allocation-leaf adjustment. Their module hashes are:

- FreeBSD 14.5: `67d50cd60a9c646145d268ac95faa42b73747d728897de5b0d1261e064c2b16f`.
- FreeBSD 15.2: `408b3dac41d4e14d5255cc0a0401019c4647f92c3b9f5794ba96fdb69297d1e2`.

The final normal modules also exercise the small 256-byte/no-ftype
profile on 14.5 and the small 512-byte/ftype profile on 15.2, as
reflected in the qualification table. The large V4 fixtures model the
disk size and AG geometry, not all production data; the exact last-AG
physical-address test is separate. The new small shortform conversion
has not been separately qualified with a parent inode above 32 bits.

### V5 live entries across parent boundaries

The wide Linux-created fixture contains 280,000 distinct directory names
referencing **one shared, empty inode**. This isolates DA and BMAP
mutations from inode allocation at that population. The original DA
tree has two internal children, 818 leaf pages and a fixed root
(821 index pages). Two independent clones delete 441 selected names:

| Direction | Live hash records moved | Remaining ordinary entries | Retired physical index blocks |
|---|---:|---:|---:|
| Into left parent | 98 | 279,559 | 1 |
| Into right parent | 122 | 279,559 | 1 |

Each guest re-enumerates all live entries and checks removed lookups,
sampled live lookups, and the shared inode's link count. The independent
auditor verifies every mapped data address, hash-to-name bijection,
parent maximum keys, reciprocal sibling links, logical BMAP extents
and summary counts. The surviving page in the leftward operation has
a larger highest key; in the rightward operation its lowest key
decreases. The directory's allocated space changes from 24,416 to
24,408 units of 512 bytes (one 4 KiB block returned).

The final normal modules repeat both directions. The original
cross-parent results in this run were obtained before the subsequent
V5 allocation capacity change and are retained as preliminary evidence.

### V5 recursive internal join on Linux-fragmented allocation trees

On a separate clone Linux first removes 150,817 names from selected
leaves. The resulting valid filesystem contains 129,183 ordinary names
and a 390-leaf DA tree with two internal parents (197 and 193 leaves).
Its directory BMAP has five external leaves, 1,031 extents and two
free-space summary pages.

The first exploratory FreeBSD trial removed the requested entries but
could not physically retire a DA page. It failed the probe's physical
block-count assertion, despite a clean offline check. On the compacted
seed, `xfs_db -r -c 'agf 0' -c 'addr bnoroot' -c 'p numrecs'`
reported **386 BNOBT records** in the single leaf, exceeding the former
121-record editor limit; the RMAP tree had 9 blocks. The subsequent
full-capacity leaf adjustment and a selection that avoids the existing
BMAP minimum-fill boundary allowed actual reclamation.

The final selection removes 5,225 additional names from 20 isolated
leaves. Both kernels physically return 22 4 KiB blocks: 20 leaves and
both old internal parent pages. The fixed DA root contracts from level
2 to level 1; one root directly addresses the remaining 370 leaves.
The directory has 123,958 ordinary names and 1,014 BMAP extents.
The allocated 512-byte unit count drops from 20,984 to 20,808.
All ordinary names, the exact link count, directory mappings, sibling
links and hash keys are independently verified after FreeBSD and Linux
RW remounts. Offline repair is clean. This is a recursive internal-parent
merge, not evidence that every arbitrary-depth DA or BMAP mutation is
implemented.

A separate host-only boundary test compiles the allocation-leaf editor
extracted verbatim from the source with AddressSanitizer and UBSan.
It round-trips the full 505 records, verifies coalescing at capacity,
rejects an independent 506th record without modifying the serialized
leaf buffers, and reinserts into the newly freed slot. LeakSanitizer is
disabled for this sandbox (ptrace restriction); address/undefined
behavior instrumentation remains enabled. This boundary is a host
unit test, not a Linux-created 505-record disk fixture. The actual
Linux-fragmented disk case starts at 386 records.

### V5 dense root contraction

A separate Linux-created small fixture contains 600 hard-link names in
a two-leaf DA tree. Deleting 224 entries leaves 376 names; the fixed
root changes from DA node to Leaf1. Both external index child pages
and the now-redundant XDF3 free-space summary page are returned.
Allocated 512-byte units change from 72 to 48. The independently
checked dense best-space table replaces the summary. No sparse Leaf1
editor or unrestricted multi-AG contraction is claimed.

### Journal interruption and replay

Diagnostic builds apply `fault-join.patch` to a separate private copy
of the source. The option `stopjoin` arms the already-staged optional
layout transaction after the namespace unlink is durable. One build
stops immediately after journal COMMIT; the other stops after five
directory home-page writes, before allocator checkpoint. Each guest
is unmounted without marking the outstanding transaction clean.
The offline Debian checker must refuse the intentionally dirty image
before recovery. Linux mounts RW with journal recovery, independently
verifies the 279,559 names and link count, creates/reads/removes an
ordinary test file, and unmounts. The complete DA structural auditor
and Debian `xfs_repair -n` verify the recovered image.

The fault option is not a supported mount option in the release build.
These tests establish Linux replay of specific transactions emitted
by this driver, **not** unrestricted native recovery of Linux journals.

## Large volume and rsync regressions

The final normal modules exercise the 20 TB V4 profile with 4,882,811,520
blocks, 19 AGs, 256-byte inodes and no ftype, and the 20 TiB V4 profile
with 5,368,709,120 blocks, 32 AGs, 512-byte inodes and ftype. File and
BMAP-boundary operations reach high inodes and actual physical
positions in AG18 and AG31. The independent map checker verifies
physical byte offsets 19,791,209,451,553 and 21,303,038,029,857,
respectively. These regression probes use Linux read-only readback
after the FreeBSD operations and clean offline repair (the wider
current set separately includes Linux RW checks).

Native V5 formatting tests create 20 TiB + 32 MiB with 81 AGs,
then create, overwrite, append, truncate, write sparse files and check
55 independent payloads in 55 AGs including the short last AG.
Linux read-only readback, physical map checks and independent RMAP
audit verify the result. The exact formatter source and utility were
unchanged from the previous release.

Actual upstream rsync 3.4.1 tests interrupt a transfer, resume it,
verify sparse placement and content, perform an incremental update and
delete obsolete data, with FreeBSD readback and separate Linux RO/RW
mounts and offline repair transcripts. The qualification table
identifies complete test profiles. Prior reports retain the broader
large directory, hard-link, open-file replacement, deep BMAP and
journal-wrap tests. The synthetic workload does not qualify every
production rsync or a volume filled with millions of distinct inodes.

## Reproducing the new tests

Use prepared matching guest and compiler sysroots; see the test setup
in `tests/v4trim/lab/env.example`. Set `ROOT`, `WORK`, `D`,
`LINUX_KERNEL`, `LINUX_MODULES`, and `BUSYBOX` for the private
directory. Provide the normal module as `WORK/window-14.5/xfs.ko` and
`WORK/window-15.2/xfs.ko`. The current `build.sh` builds the probes
for 280,000 entries by default or 600 with `ENTRY_COUNT=600`. Use a
separate work directory for each fixture.

For wide DA cases:

```sh
bash "$ROOT/tests/dev14.12/build.sh"
bash "$ROOT/tests/dev14.12/run-da5.sh" seed wide-seed.img
cd "$WORK"
python3 "$ROOT/tests/dev14.12/audit-da5.py" wide-seed.img \
  --select-cross-live --targets left.targets --selection left.json
cp --sparse=always wide-seed.img left.img
bash "$ROOT/tests/dev14.12/run-da5.sh" cut left.img 14.5 left-cut \
  left.targets left.targets
python3 "$ROOT/tests/dev14.12/audit-da5.py" left.img --verify-cross left.json
bash "$ROOT/tests/dev14.12/run-da5.sh" linux-rw left.img left-linux left.targets
```

Use `--select-cross-right` for the opposite direction. For the recursive
case, use `--select-compact 428` on the wide seed, copy the seed and
apply the first selection with `linux-prepare`, then use
`--select-recursive` on the compacted clone. Combine both deletion
manifests with `sort -nu` and supply the combined list for the
post-remount verification. For the root contraction, compile the
600-entry fixture and use `--select-root-collapse` and
`--verify-root-collapse`.

For fault tests, apply `fault-join.patch` to a disposable source copy
with `patch -p1`. Build via `tests/legacy/cross-build.sh` with
`fault` or `fault-partial`; use the resulting diagnostic module
only in the disposable test guest and the `fault` operation of
`run-da5-fault.sh`. Never install the diagnostic module.

For V4, use `run-shrink.sh seed image.img 20tb` or `20tib`,
then the `block`, `local`, `grow` and `empty` operations with
the appropriate FreeBSD release and log stem. The `linux-rw` phase
verifies the corresponding state after Linux remount. Small
`v4-256` and `v4-512` seed profiles are also available.
`space-capacity.sh` exercises the allocation leaf editor without
opening a disk. `check-results.py` summarizes the retained transcripts
and refuses to infer successful missing phases.

## Exploratory and environment issues

Four initial large-image repair attempts used an insufficient 1 GiB
memory cap; the checker refused the budget before checking the
filesystem. Those transcripts are preserved and counted separately,
not counted as clean repairs. The checks were rerun with the required
budget. Early small V4 tests were interrupted by a test runner edit;
their final replacements completed with the packaged module. An
earlier 15.2 DA root contraction guest was terminated after its clean
unmount and success marker, but was independently checked with Linux
and offline repair. The final normal-module root contraction was
repeated with a completed guest shutdown on both releases.

## Remaining compatibility limitations

This alpha is not on-disk write-equivalent to Linux. V5 BNOBT/CNTBT
changes remain limited to supported single leaf trees and allocation
tail conditions. General free-space promotion, cross-AG and deep
RMAP/INOBT/FINOBT mutations remain incomplete. Some BMAP mappings,
underfull branches, shared extents, feature combinations and sparse
directory forms prevent optional reclamation. V4 compaction is
restricted to exact small mappings; rename does not trigger the new
small-format reclamation. General native replay of Linux journal
records, arbitrary outstanding deferred operations and persistent
orphan recovery after a crash remain incomplete. Actual Linux
interoperability is proven only for the documented synthetic fixtures.

The full release archive preserves source and earlier evidence; the public
source repository does not publish private raw transcripts or prebuilt
modules. Both retain the native repair corresponding source and notices.
No benchmarks, real hardware tests, or production safety are claimed.
