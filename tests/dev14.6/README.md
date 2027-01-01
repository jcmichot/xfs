# V5 BMAP retirement and indexed-directory compaction — alpha.0.2-dev14.6

**ALPHA. Use disposable regular image files in isolated guests only.
Never attach production data or the only copy of any data.**

## Base and scope

The private, verified alpha.0.2-dev14.5 source archive is the base:

`07b77a1aa3c3e004fe45fbdf464d6de039cb922f461c72956219a80804ce8e51`

Previous V4 and V5 work and validation reports are preserved. No
filesystem format, native formatter or native repair source changes
are introduced. No publication or GitHub operation was performed.

### V5 final unlink and replacement

- Walk and validate the external BMAP data fork, its long-format node
  headers, CRC, UUID, owner, child minima, level, sibling chains,
  extent count, physical overlap and total allocated block count.
- Validate reverse mappings, including unwritten preallocation and
  BMAP metadata ownership. Release the data and BMAP blocks as part
  of the same journal transaction as the inode and namespace change.
- Support regular files with a non-final hard link without releasing
  the mapping. Retire closed regular files on final link removal or
  replacement. Check mapped directory emptiness and validate dot,
  dotdot, index and free-space metadata before retirement.
- Resolve real AGF BNO, CNT and RMAP roots. Linux can promote the
  roots away from their initial locations. Use the actual superblock
  private inode numbers, allowing ordinary Linux inode 132.
- The retirement walker is deliberately bounded (2048 data extent
  records, 128 external BMAP pages, 32 allocation groups, 8192
  directory blocks, subject to reverse-map/free-tree and journal
  capacity). It is not a general arbitrary-depth allocator.

### Indexed directory shrink

The old editor rejected the last entry in a nonzero data page if a
dense donor could not be found. Simply retaining an empty mapped page
is not acceptable: Linux repair may request a rebuild.

The compactor relocates a singleton into a verified destination
space without changing its name or inode, updates the DA index
address and free-space summary, and releases the old mapping and
reverse mapping in a separate atomic layout transaction. It runs
under the inode lock before deletion when needed and opportunistically
after deletion. It supports empty attribute forks (the data fork can
be smaller than 336 bytes) and the existing RMAP tree path. A sole
BMAP leaf can shrink below the usual non-root minimum and collapse
into the actual inline extent capacity, freeing the BMAP page in
the same transaction. The indexed deletion path continues to use
the checked large editor after the BMAP collapses, including dense
inline extent directories. When no free slot can receive the singleton,
the first data page can donate a regular name, symlink or child
directory name, but never dot or dotdot. This avoids a dead end when
every other directory name fits exactly in the first page.
Unsupported compaction layouts may still
refuse deletion; no successful unlink is followed by a reported
optional compaction error.

### Fixture and reproduction

The real Linux XFS driver creates a 512 MiB image with 4 allocation
groups, V5 CRC, RMAPBT, 512-byte inodes, 4 KiB blocks, no reflink and
a 64 MiB internal log. Two directories each have 1200 regular files
with 180-byte names. Linux produces 63 extents and 65 allocated
blocks per directory with an empty attribute fork at forkoff 24.
The test includes BMAP regular files with 125 and 1037 extent
records, including unwritten preallocation, a hard-linked file,
and cross-parent rename replacement. The seed geometry and
read-only repair output are retained.

The test harness uses the matching FreeBSD 14.5 and 15.2 kernels and
sysroots with the normal kernel module. It runs upstream FreeBSD
rsync 3.4.1, not a simulator of rsync. The directory deletion test
has a separate unmount/repair checkpoint *before* rmdir. Then the
test removes/replaces the empty directories and copies a mixed
tree with rsync -av, rsync -avH, changes its payload, performs an
incremental sync, checks a checksum dry run, and verifies the tree
after remount. The Linux readback test also checks the hard links,
symlink target, mode and payload. The Linux RW test makes a further
native mutation. Offline checks use real Debian 13 xfs_repair 6.13.0
with -n -m 1000 -f on a byte-identical private sparse copy after
unmounting. No repair is performed to manufacture a passing result.

Run the included scripts with the isolated lab environment described
in tests/v4trim/lab/env.example. Set RSYNC_BUILD to the directory
containing the two architecture-matched upstream rsync executables.

```sh
bash tests/dev14.3/build.sh
bash tests/dev14.6/build.sh
bash tests/dev14.6/run-retirement.sh seed seed.img
for version in 14.5 15.2; do
    cp --sparse=always "$WORK/seed.img" "$WORK/check-$version.img"
    bash tests/dev14.6/run-retirement.sh empty "check-$version.img" "$version" "empty-$version"
    bash tests/dev14.6/run-retirement.sh finish "check-$version.img" "$version" "finish-$version"
    bash tests/dev14.6/run-retirement.sh read "check-$version.img" "read-$version"
    bash tests/dev14.6/run-retirement.sh linux-rw "check-$version.img" "linux-rw-$version"
    cp --sparse=always "$WORK/seed.img" "$WORK/fault-$version.img"
    bash tests/dev14.6/run-retirement.sh fault "fault-$version.img" "$version" "fault-$version"
done
```

All commands above use private regular image files. The fault test
builds a separate diagnostic module, stops after a durable commit
before home writes, verifies that offline repair rejects the dirty
journal, and uses the Linux kernel to replay it before checking
the surviving names and payload. No diagnostic module is shipped.

## Exploratory results (not counted as passes)

- Before compaction, both kernels refused 57 of the 1200 deletes in
  the first fragmented directory (EOPNOTSUPP). The 14.5 partially
  deleted image passed offline repair; the refusal preserved its
  metadata.
- Enabling compaction for a sole BMAP leaf allowed both rsync runs
  to remove all 2400 names, but Debian repair detected eight empty
  mapped data pages **per directory** after conversion to inline
  extents. That build failed the intermediate validation.
- Routing dense node-format deletion through the checked editor
  preserved metadata but both kernels still refused one unlink,
  entry-00020. At that point the first data page had no room for
  the singleton in data page one; excluding block zero as a donor
  caused the dead end. The partial 14.5 image passed offline repair
  and its mapping and singleton are recorded in the results.
- Allowing block zero to donate ordinary names resolved the final
  singleton. Both 2400-file deletion trials and their intermediate
  offline checks passed. The following rmdir failed at the DA
  pointer validation: a local child count shadowed the total extent
  count. Correcting that bound in the final build resolves the
  retirement validation without changing the deletion or replay
  paths.

## Remaining scope restrictions

Open final-link unlink, populated attribute forks, shared/reflink
extents, general allocation-tree balancing, arbitrary cross-AG
directory punches, full DA Leaf1 shrink and all crash boundaries
remain unqualified. The separate dev14.5 empty/repopulate/remove
workload exposed non-coalesced adjacent AG-metadata RMAP records;
it must not be assumed fixed by the directory singleton correction.
The production-sized V4/V5 results in the earlier reports are previous
builds' evidence, not new dev14.6 production-scale tests. A clean
repair check covers only the fixture examined and is not a proof of
data integrity or general Linux compatibility.

## Validation results (1 January 2027)

Both FreeBSD systems ran the real amd64 GENERIC kernels in isolated
QEMU guests (14.5-RELEASE and 15.2-RELEASE); kernel modules and fixture
programs were cross-compiled with matching FreeBSD source headers
and sysroots, with warnings treated as errors including -Wcast-qual.
The Debian host was 13.7 (trixie), xfsprogs 6.13.0.

The final-directory count correction was applied after the empty3
checks. The finish4 checks use the final packaged normal modules on
copies of those validated empty images, without repairing the
images. All completed checks below passed on both kernel releases.

| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |
|---|---|---|
| Single-leaf and multi-leaf BMAP file final unlink | PASS | PASS |
| Last hard link and cross-parent file replacement | PASS | PASS |
| Nonempty rmdir/replacement rejected | PASS | PASS |
| Two 1200-entry rsync deletions, checksum dry runs | PASS | PASS |
| Debian offline repair of retained empty directories | PASS | PASS |
| Empty rmdir and cross-parent directory replacement | PASS | PASS |
| rsync -av, -avH, incremental update and checksum dry runs | PASS | PASS |
| FreeBSD RO mount, contents, symlink, hard links and permissions | PASS | PASS |
| Debian offline repair after finish4 | PASS | PASS |
| Linux RO readback and subsequent Linux RW mutation | PASS | PASS |
| Debian offline repair after Linux RW | PASS | PASS |

All listed offline checks completed with xfs_repair exit code zero.
The retained empty directory geometry (empty3-14.5.geometry) shows
both directories converted from 63 extents and 65 allocated blocks
to four extents and five allocated blocks: one 4 KiB data page,
the DA root, two DA leaves and the free-space summary. The attribute
fork offset remains 24. No empty mapped data page remains.

The seed had 98,194 free filesystem blocks and 149 free inodes of
2,560 allocated inode slots. After deleting the two directories'
contents and the fragmented files, both systems had 114,332 free
blocks and 2,551 free inodes. After rmdir, replacement, creating
the mixed copy and its incremental update, both had 114,339 free
blocks and 2,548 free inodes, unchanged after Linux's temporary
file creation/removal. This is a net return of 16,145 blocks
(66,129,920 bytes) and 2,399 used inode slots across the entire
fixture, including new allocations. It is not a general capacity or
performance benchmark.

The results/ directory contains unmodified final guest and read-only
repair transcripts, geometry and counters, and the module SHA-256
fingerprints. Earlier exploratory guest logs are filtered to
diagnostic lines when large; their original failures are not counted
as passes.

### Final packaged-build repeats

The final normal modules, with the corrected directory extent-count
bound, repeated the entire empty/finish sequence from fresh copies
of the original Linux seed on both FreeBSD releases (empty5/finish5).
Both rsync deletion lists contain exactly 2400 deleted entries and
no rsync errors; both checksum dry runs and all FreeBSD readback
assertions succeeded. Debian xfs_repair -n returned zero at both
checkpoints for each release. The final counter values are identical
to finish4. Linux RO and RW cross-platform readback and subsequent
repair checks of finish4 used those same final normal modules.
The two diagnostic fault5 builds also use the final source; both
detected the intentionally pending journal, replayed it under Linux,
verified the surviving payload and returned zero from offline
xfs_repair -n. The diagnostic builds are not included in bin/.

The packaged modules are the exact normal binaries loaded in those
final tests. Build compilation was done on Debian with matching
FreeBSD sysroots; runtime validation used the actual two FreeBSD
kernels, not a Linux emulation of their VFS API. Installation rules
and native userland binaries are inherited unchanged. A full
/usr/src tree on real USB media, overall XFS V4/V5 parity, 20 TB
production-shaped retesting of this revision, and all forms of
rename/repopulate/crash recovery are not certified by these tests.
