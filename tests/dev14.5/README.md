# Indexed namespace retirement and directory moves — alpha.0.2-dev14.5

**ALPHA. Use only disposable regular image files in isolated guests.
Never use a production disk or your only copy of any data. There is no
guarantee of data integrity or recoverability.**

## Base and preservation

The verified private dev14.4 archive was used as the development base:

`1144837ee2fe75efe3369fec475b7e0cfb8fb39181b258ed4d9a5e0989d7b5fe`

The dev12.4/dev13 merge was not repeated. The dev14 statfs, setattr,
RMAPBT, make install and v4_resize advances, the dev14.1 links,
dev14.2 V4 multi-extent preallocation/hole/BMAP-boundary corrections,
dev14.3 V4 links and namespace work, and dev14.4 actual rsync/AG
allocation fixes are retained. The native newfs_xfs and xfs_repair
sources are unchanged. No on-disk format changes were introduced.

## Changes

### V4 final retirement

- The V4 mapping validator recognizes directory data, DA index and
  XD2F free-summary logical address regions rather than confusing
  high logical directory offsets with the file size.
- Validate emptiness against actual dot/dotdot records, data tags and
  directory hash entries before staging allocator changes. An empty
  mapped directory may be removed or replaced, and its supported
  data and metadata extents returned to free space with the inode.
- Support bounded final unlink and replacement of a V4 regular file
  whose fork has a level-one external BMAP, releasing its leaf pages
  as part of the legacy journal transaction. The current bounded
  retirement reader supports up to seven full external leaf pages
  (up to 1,785 extent records, subject to transaction and capacity
  checks); this is not unrestricted deep BMAP retirement.
- Name edits, inode bitmap and accounting, and the block releases
  are staged before the durable namespace commit.

### V5 moves and replacement

- Move block, Leaf1, node or BMAP-backed children, as well as shortform
  children. For mapped children, validate the first data block's
  CRC, UUID, owner, disk address and dot entries. Log the correct
  data/block format when updating dotdot.
- Replace a supported empty directory in the same or another parent.
  Stage the moving child's ctime and dotdot, parent link counts,
  and victim namespace retirement in one transaction. Merge images
  when several affected inodes occupy the same inode cluster.
- Follow ancestors with constant memory and cycle detection, rather
  than the old 256-hop driver cap.

### V5 mapped directory retirement and geometry

- Validate the empty directory's entire inline extent mapping,
  including data/index/free summary pages and their metadata checks,
  then stage a single allocator snapshot for each involved AG.
- Retire every supported exact RMAP owner, return extents and update
  the common superblock and AGF/AGFL, without overwriting the inode
  allocator's staged AGI sector. Use AGF-recorded root block numbers
  for BNOBT, CNTBT and RMAPBT in this retirement path, not hardcoded
  mkfs root positions. BNO and CNT must still be leaf roots.
- Use the existing checked bounded height-two RMAP editor (at most
  49 tree blocks) when necessary to cover extents in more than one
  RMAP leaf. Other supported trees use a selected RMAP leaf/path; a
  fully general editor for independent paths is still missing.
- In the bounded LeafN editor, keep a stale separator if the last
  live entry is removed; compact stale slots before later insertions.
  This permits final indexed directory retirement without making an
  empty LeafN disappear independently of its parent.

## Test environment and safety

Strict Clang 19/LLD cross-builds with matching amd64 FreeBSD 14.5 and
15.2 kernel source, generated vnode headers and userland. The modules
actually ran inside FreeBSD guests; no claim of native kernel
compilation inside a FreeBSD guest is made here. The prepared Debian
13 kernel 6.12.117+deb13-cloud-amd64 runs the Linux readback/replay
guests. Offline tools are upstream xfsprogs 6.13.0 rebuilt on Debian
13.7; see the dev14.3 tool build notes.

Real upstream rsync 3.4.1 (protocol 32), compiled for each FreeBSD
userland, is the same verified upstream source/build configuration
described in tests/dev14.4/README.md. No rsync source patch, syscall
emulation, or replacement copy utility was used. These are local
archive copies with a reduced optional-feature build; no SSH/network,
ACL/xattr, device-node, special-file or sparse-preserving rsync claims.
Ordinary hard links are separately exercised using real `rsync -avH`.

The host never mounts the XFS images. All writes happen in networkless
QEMU guests or the upstream formatter acting on new regular images.
No real disk or GitHub repository was written. No benchmark was run.

## Namespace tests

### Linux V4 (20 TB and 20 TiB)

Two Linux-created profiles:

| Parameter | 20 TB | 20 TiB |
|---|---:|---:|
| Image bytes | 19,999,995,985,920 | 21,990,232,555,520 |
| Block / sector bytes | 4,096 / 512 | 4,096 / 512 |
| Inode bytes | 256 | 512 |
| Nominal AG blocks | 268,435,455 | 167,772,160 |
| AG count / final AG | 19 / 18 | 32 / 31 |
| ftype | 0 | 1 |

The 20 TB profile matches the reported device capacity and AG geometry,
but uses a 64 MiB internal v2 log rather than the real 521,728-block
log. The earlier exact-log production-profile tests are preserved
in tests/production-v4; these tests do not repeat that exact journal
geometry or the full 85–109 million live inode workload.

Each seed has 6,500 existing 180-character filenames in a large
Linux BMAP-backed directory. Within the original tree, real
`rsync -av --delete` removes 1,910 files spread across block, Leaf1,
node and BMAP-backed directories (plus a fragmented BMAP regular
file), then removes those directories. The test also replaces a
Linux-created indexed directory after verifying rejection of a
nonempty victim and replaces a separate BMAP regular file. It
checks source disappearance, surviving contents, parent relationship
and inode counts. A checksum dry run checks that the retired rsync
tree is empty. Remount FreeBSD RO, independently verify all 6,500
original payloads and replacement data; boot Linux RO, then RW and
create/remove a new file, and run offline xfs_repair -n after each
clean write sequence.

Expected net used-inode count: 9,203 -> 7,148 (2,055 fewer).
Expected observed free-block return in this fixture: 4,451 blocks
(18,231,296 bytes), including data and metadata.

### Linux V5 (512 MiB)

Linux creates a four-AG V5 filesystem with CRC, RMAP, FINOBT,
sparse inode chunks, bigtime and nrext64; reflink is disabled in this
particular fixture. The original large BMAP parent has 325 extents
and 6,500 long names. Linux also creates a nested tree of block,
Leaf1 and node directories, 710 files in total and an indexed
replacement victim with 140 entries.

The test deletes the replacement victim's children and replaces it,
then actually copies another 710 files with `rsync -av` into a new
FreeBSD-allocated tree. A checksum dry run verifies no differences.
Actual `rsync -av --delete` removes each entire nested tree, including
the intermediate directories; a checksum dry run follows each
deletion. Both Linux-created and FreeBSD-created directory layouts
are exercised, including multiple AGs and a Linux promoted RMAP
root (AG0, root block 7 instead of the original block 5).

Then perform 12 moves of the four original Linux-created indexed
children, leaving each one in the new parent. Verify 7,135 original
files, child inode identities, dotdot, directory mtime, parent
nlink, rejected cycles and rejected nonempty replacement. Exercise
same-parent and cross-parent replacement in the 325-extent BMAP
parent and an ancestry chain 270 levels deep. Verify again after
FreeBSD RO remount, Linux RO and Linux RW.

The optional (not yet qualified) `XFS_RSYNC_REUSE=1` run empties the FreeBSD-created
indexed node in place, repopulates it with actual rsync, checks the
contents with a checksum dry run, and then executes the same full
retirement workload.

### Exploratory failures (retained, not counted as passes)

The initial V5 tree deletion reached the bounded LeafN's last live
entry and failed with EOPNOTSUPP. The stale-separator fix allowed all
names to be removed, but rmdir still failed because Linux had
promoted the AG0 RMAP root to block 7 while the retirement allocator
assumed block 5. The intermediate images remained mountable but
xfs_repair -n returned 1 and reported empty data blocks which it
would junk/rebuild. These are real failures, not successful
validations. After selecting AGF root addresses for retirement,
the diagnostic retry of the same empty node succeeded and its
offline repair returned 0. Fresh normal-module tests follow.

A separate empty/repopulate/remove workload runs the same V5 node through
an extra rsync deletion and copy before retiring it. Both the 14.5 and 15.2 guests
reported `V5_RSYNC_STALE_REUSE_OK`, successfully removed both trees and
verified contents after its FreeBSD RO remount, and the inode counters
matched. **However, the final offline repair returned status 1 on both:** adjacent
RMAP records for AG metadata owner -5 at (AG1, blocks 673 and 674–675)
should have been merged. This repeats a distinct allocator
canonicalization problem rather than an application-level copy failure.
The extra test is therefore NOT a passed filesystem validation. Its
raw repair output and xfs_db RMAP dump are preserved. No Linux RW
readback was attempted after the failed offline check.

## Large addressing and native formatter regressions

The dev14.2 window exercise independently tests V4 writes across
Linux-created preallocated extents, holes and BMAP boundaries,
overwriting, truncating, and payloads at logical offsets above
16 TiB. The checked physical last-AG payload offsets are
19,791,209,451,553 bytes (20 TB AG18) and
21,303,038,029,857 bytes (20 TiB AG31). These are actual physical
offsets obtained from xfs_db, not merely a large sparse logical size.

Native V5 newfs_xfs creates 20 TiB + 32 MiB (21,990,266,109,952 bytes)
images with 81 AGs and a short last AG. The independent exercise tests
RW mounting, regular file creation, overwriting across EOF, append,
truncate, sparse writes above 16 TiB logical offset, allocation in
55 AGs and readback after remount. The last AG80 payload starts
at byte 21,990,232,604,672. Linux independently checks all 55
payloads and the sparse/truncated contents. Offline Debian
xfs_repair -n checks after format and after writing.

## Journal tests

Separate diagnostic modules with the existing fault-injection flag
stop after the durable COMMIT but before home updates. For each
FreeBSD version, independently exercise V4 mapped-directory
retirement, V5 indexed-child move, V5 empty-directory replacement
and V5 mapped-directory retirement. xfs_repair -n must first reject
the intentionally dirty log, then Debian Linux RW replays it,
verifies content/dotdot/counts and unmounts. Run xfs_repair -n
again and require status zero. A fifth case for each OS starts from the
Linux-created seed with AG0 RMAP root 7, deletes all children of the
indexed node while leaving its map, stops after the final rmdir commit,
and verifies that Linux recovery removes the node and preserves all
6,500 original payloads. The pre-replay repair flags the dirty log
and the known empty data-page condition; post-replay repair must be
clean. These tests are Linux journal interoperability for the tested
transactions, not complete recovery of arbitrary Linux logs by
FreeBSD.

## Reproduce

Use the prepared lab documented in tests/v4trim/lab/env.example
with the matching FreeBSD sysroots and upstream Debian tools.
WORK must be empty, private and hosted on a sparse-capable
filesystem that supports regular files above 20 TiB.

```sh
export ROOT=/path/to/extracted/xfs-FreeBSD-alpha.0.2-dev14.5
export WORK=/path/to/empty/private-work-directory
export RSYNC_BUILD=/path/to/private-rsync-build-directory
bash "$ROOT/tests/dev14.4/build-rsync.sh"
bash "$ROOT/tests/dev14.4/build.sh"
bash "$ROOT/tests/dev14.5/build.sh"
bash "$ROOT/tests/dev14.5/run-matrix.sh"
```

These grouped commands reproduce the individually executed
workloads; the monolithic matrix script was not itself run.
The optional reuse test can also be run by setting
`XFS_RSYNC_REUSE=1` for the V5 namespace write scenario.

For each fault build, use a separate empty WORK:

```sh
bash "$ROOT/tests/dev14.5/build-fault.sh" 14.5
for operation in v4retire v5move v5replace v5retire; do
    bash "$ROOT/tests/dev14.5/run-fault.sh" "$operation" 14.5
done
```

Repeat in a new WORK for 15.2. To exercise the dynamic root case,
retain a newly created seed from the normal V5 namespace runner and
point DYNAMIC_SEED to that regular file; it must have AG0 RMAP root 7.

```sh
export DYNAMIC_SEED=/private/work/dev145-v5-retire-seed
bash "$ROOT/tests/dev14.5/run-fault.sh" v5dynamic 14.5
```

Do not install the diagnostic module.

## Remaining restrictions

- **Partial indexed deletion is not fully correct:** the bounded V5 DA
  deletion path can leave empty mapped data pages in a retained
  directory. Linux xfs_repair may report these as a required rebuild
  if the overall deletion is interrupted or the directory is kept.
  Successful whole-tree removal and clean final checks do not prove
  that an intermediate deletion is safe. Full atomic DA/data-page
  reclamation is still required. The extra empty/repopulate/remove
  test also exposes missing RMAP coalescing for neighboring AG metadata
  owner records; this is a separate open allocator bug.
- V5 empty-directory retirement requires an inline extent fork and
  supported allocator trees. General external BMAP retirement,
  RMAP mutations across arbitrary independent paths, and large or deep
  BNOBT/CNTBT/INOBT/FINOBT updates remain incomplete. The V4 retirement
  path is also bounded by its supported mapping and journal layout.
- Open last-link removal, general tree shrink/reclamation, additional
  geometries, full crash recovery, concurrency, quota/realtime,
  reflink/CoW feature combinations, and unrestricted Linux parity
  are not qualified here.
- The eight core functions pass specific large-volume fixtures; this
  does not make them unrestricted. The actual very full production
  volumes and their 85–109 million allocated filenames/inodes
  have not been copied or mounted. Do not use any of these alpha
  modules on them, even to perform a read-only test.

## Immediate follow-up

1. Reproduce the optional rsync empty/repopulate/remove workload and
   coalesce AG-owner RMAP allocations canonically, including adjacency
   across leaves. Preserve exact metadata retirement semantics: merging
   a -5 owner record must not prevent a later block-range release or
   AGFL transfer. Add a dedicated RMAP allocation/retirement regression
   and require clean Debian repair before claiming this workload.
2. Stage data-page punching and free-summary updates for retained
   directories, including the last live entry in a LeafN, in the same
   transaction as namespace edits. Verify every interrupted step, not
   just the complete rmdir.
3. Extend retirement of V5 directories and ordinary files to external
   mapping trees with arbitrary supported depth and more general
   allocation trees. Exercise actual Linux-grown tree roots and
   multiple independently modified leaves.
4. Continue the production-shaped V4 allocation and inode-tree
   experiments, avoiding real disks and preserving all previous
   validated cases.

## Final validation results (1 January 2027)

The two packaged normal modules are the builds used in the matrix
below. Their SHA-256 values are in results/module-sha256.txt.
No fault-injection module is distributed in bin/. Native formatter
and repair utility sources and their packaged binaries are unchanged
from dev14.4; the formatter rebuild matched byte for byte.

| Workload (normal module) | FreeBSD 14.5 | FreeBSD 15.2 | Independent Debian 13 check |
|---|---|---|---|
| V4 20 TB, Linux seed, indexed retirement and replacement | PASS | PASS | RO/RW readback, repair -n 0 after FreeBSD and Linux writes |
| V4 20 TiB, Linux seed, indexed retirement and replacement | PASS | PASS | RO/RW readback, repair -n 0 after FreeBSD and Linux writes |
| V4 20 TB, preallocation/hole/BMAP window, AG18 | PASS | PASS | Linux readback, repair -n 0 |
| V4 20 TiB, preallocation/hole/BMAP window, AG31 | PASS | PASS | Linux readback, repair -n 0 |
| V5 native 20 TiB + 32 MiB, 55 AGs used, last AG80 | PASS | PASS | Linux readback, repair -n 0 after format and write |
| Linux V5 indexed rsync create/delete and directory moves | PASS | PASS | RO/RW readback, repair -n 0 after FreeBSD and Linux writes |
| Linux V5 ordinary rsync -av/-avH and incremental update, 214 rename regression | PASS | PASS | RO/RW readback, repair -n 0 after FreeBSD and Linux writes |
| V5 extra empty/repopulate/remove rsync variant | FAIL (repair 1) | FAIL (repair 1) | Adjacent AG owner RMAP records need merging; no Linux RW after failed repair |
| Diagnostic journal replay (separate instrumented modules) | 5/5 PASS | 5/5 PASS | Dirty log rejected, Linux replay, contents, repair -n 0 |

All normal-module PASS cases above checked the payload after the
FreeBSD write/remount step and independently under Linux. The
ordinary rsync regression on 14.5 was repeated with the final module.
The 15.2 result uses the final build used from 19:36. Earlier
exploratory logs are preserved separately and are not counted as
final passes. The full convenience matrix shell script was not
invoked as one monolithic run: its component tests were executed
individually or in profile loops; the evidence is the guest logs and
the repair outputs. This is a bounded regression suite, not a proof
of crash consistency and not an exhaustive compatibility test.

The V4 namespace fixtures on both systems and both geometries released
2,055 used inodes (9,203 -> 7,148) and returned a net 4,451 filesystem
blocks (18,231,296 bytes). The V5 normal namespace fixture on both
systems recorded 8,000 -> 7,147 used inodes, 8,192 -> 8,704 allocated
inode slots and 100,268 -> 100,230 free blocks (net -38, including
new allocations and retained metadata), with clean offline checks.
This is not a claim that all V5 metadata was physically reclaimed.

Results are preserved under tests/dev14.5/results/:
- dev145-finalcode-v4-*, dev145-finalcode-window-*,
  dev145-finalcode-native-* are final-build repeats.
- dev145-v5-retire-*-final-* are the successful V5 directory matrix.
- dev145-finalcode-rsync-v5-14.5-* and dev145-rsync-v5-15.2-*
  are the final ordinary rsync regression logs.
- dev145-v5-reuse-* records the additional failure on both releases.
  Both RMAP dumps contain AG1 records [673,1,-5] and [674,2,-5].
- final-fault-14.5/ and final-fault-15.2/ contain the five diagnostic
  Linux replay trials per release, including promoted RMAP root 7.
- Earlier exploratory logs remain available for reproducing failures.

A clean xfs_repair -n result is necessary evidence of on-disk
compatibility for these fixtures but does not guarantee safe writes.
The separate failing workload is a release blocker for production use.
