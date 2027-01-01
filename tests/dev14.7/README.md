# alpha.0.2-dev14.7: reverse-map canonicalization and interrupted rsync

**ALPHA. Use only disposable regular image files in isolated, networkless
virtual machines. Never attach a production disk or the only copy of any
data. There is no guarantee against corruption or data loss.**

## Baseline and integration

This revision starts with the complete privately delivered dev14.6
archive, SHA-256
`a2ccbefac3734369de9fcffc0dfa6abde075afd50865cbcf2e652062b1b89033`.
Its manifest was verified before editing. The RMAP fix was developed
independently against dev14.5 while the separate dev14.6 work on BMAP
retirement and directory compaction was still active. The three
pre-existing RMAP files edited here (rmapwrite.inc, rmpath.inc and
rmbranch.inc) are byte-identical between the validated dev14.5 and
dev14.6 archives. The new implementation was integrated without
replacing or reverting any dev14.6 source and both normal modules were
rebuilt from the combined tree. The formatter and native repair
sources and their packaged binaries are unchanged. Historical test
results remain in their corresponding directories; they are not
counted as new tests of this revision.

## Fixed failure

The dev14.5 additional empty/repopulate/remove rsync workload completed
through the FreeBSD RO remount on both kernels, but Debian xfs_repair -n
returned failure because AG1 had adjacent reverse mappings
`[673,1,-5,0]` and `[674,2,-5,0]`. Owner -5 is XFS_RMAP_OWN_AG:
allocation group trees and AGFL reserve blocks, not file data.
For these metadata records, the logical offset is zero and physically
adjacent nonoverlapping ranges should be represented by one owner.

The new src/rmapag.inc groups the checked record operations so their
invariants can be tested independently:

- Verify owner, offset, nonzero length and arithmetic bounds before
  combining adjacent records. Leave inode-owned, shared-data and
  attribute/flagged records untouched.
- Coalesce staged leaf records before capacity and split calculations.
  The bounded flattened view includes leaf boundaries. Coalesce
  records when joining or redistributing staged neighbour leaves,
  including the existing cross-parent merge path.
- When the supported allocator appends a new AG metadata run, merge it
  with the preceding owner if adjacent. Reject a non-ordered or
  overlapping append instead of silently constructing incorrect keys.
- Plan a partial return of an AG metadata record before mutating it:
  require exactly one covering owner, no overlapping other owner and
  sufficient staging capacity for an interior split. After the free
  range has been accepted, apply the prefix/suffix/interior/whole-record
  edit. Recompute the record count before the tree is repacked.
- Avoid collapsing the original paired children into an overfull root
  if returning part of a coalesced record increases the record count.

The original dev14.5 extra reuse workload passes with the fix in
isolation: the two reported records become a single [673,3,-5,0]
record, and both FreeBSD versions, Linux RO and RW readbacks, offline
repair and independent RMAP audits pass. These preliminary tests used
dev14.5 plus the RMAP changes, not the combined dev14.7 modules; their
logs are under results/preliminary. The combined build also runs the
same workload; the different physical allocation and directory
compaction of dev14.6 mean its record coordinates and free-block
counts need not equal those of the preliminary build.

## Test methods

The two normal modules were compiled with Clang 19.1.7 and LLD against
the matching FreeBSD 14.5/15.2 kernel source headers and sysroots, with
warnings treated as errors. Actual amd64 GENERIC kernels
(14.5-RELEASE and 15.2-RELEASE) executed inside QEMU 10.0.13 guests.
The Debian host was 13.7 (trixie), xfsprogs 6.13.0; Linux readback
and journal replay used the Debian 13 guest. No real disk, host mount,
GitHub write or performance benchmark was involved.

The independent C probe rmap-ag.c directly includes the record
implementation. It runs under AddressSanitizer and UndefinedBehaviorSanitizer:
the exact failing pair, prefix/suffix/interior/whole return, full
capacity, conflicting ownership and boundary arithmetic, then 400
generated maps compared to an independent per-block bitmap after
each removal. LeakSanitizer is disabled because sandbox ptrace
attachment is unavailable; the probe uses fixed-size stack arrays.

The independent read-only audit-rmap-ag.py follows the on-disk RMAP
roots, iterates their children in tree order, verifies block ranges,
record limits, sibling sequence and AG-owner canonicality across all
leaves in all AGs. It accepts regular, non-symlink images with 4 KiB
blocks and 512-byte sectors. It supplements, but does not replace,
xfs_repair -n, which verifies the rest of the metadata.

The extended reuse test repeats the original additional rsync
empty/repopulate/remove sequence, then directory moves and
replacements with correct ancestry/dotdot. It checks all 7,135
remaining payloads after FreeBSD remount and again under Linux,
and verifies on-disk inode and free-block counters. The Linux-created
V5 fixture initially has 8,000 used inodes and AG0's RMAP root has
moved to block 7 with height 2 and 42 leaves.

The real rsync tests use upstream 3.4.1 (protocol 32), the same
offline-built FreeBSD executables as dev14.4, not a simulator or
pax substitution. The offline build does not enable ACLs, xattrs or
iconv. The new sequence uses rsync -avS --partial, cancels the real
sender with SIGTERM while copying an 8 MiB data file, checks that
the retained partial is strictly shorter than the source and matches
every byte, unmounts and remounts RO to verify persistence, and
checks the image offline. A separate boot resumes with
rsync -avS --partial --no-whole-file, validates a 64 MiB + 123-byte
sparse file with four data islands, and checks an empty checksum
dry-run. The subsequent rsync -avS --no-whole-file --delete
uses actual delta transfer, overwrites an interior part of the dense
file, moves sparse data islands and extends the sparse length to
68 MiB + 257 bytes, shrinks a 16 KiB file to 103 bytes, removes
one file and adds another. Verify every logical byte (including
zero-filled holes), st_size, st_blocks, mode and timestamp, then
remount and independently check Linux RO and RW content. Debian
repair is read-only and performed after clean guest shutdown.
The low --bwlimit is solely to make the cancellation deterministic;
it is not a benchmark. This does not transfer 20 TB of data, nor
simulate an abrupt host crash or network disconnect.

The Linux-created sparse rsync fixture profiles are:

| Profile | Capacity (bytes) | AGs | Nominal AG blocks | Inode bytes | ftype | CRC |
|---|---:|---:|---:|---:|---:|---:|
| V4 20 TB | 19999995985920 | 19 | 268435455 | 256 | 0 | 0 |
| V4 20 TiB | 21990232555520 | 32 | 167772160 | 512 | 1 | 0 |
| V5 | 536870912 | 4 | 32768 | 512 | 1 | 1 |

All use 4 KiB blocks, 512-byte sectors and a 64 MiB internal log.
The 20 TB capacity, nominal AG size, inode size and directory entry
format match the supplied production geometry; the log is smaller
than the supplied 521728-block journal. Historical exact-log,
fragmented-final-AG and production-sized simulated inode-tree
qualification remains in tests/production-v4. The actual volumes,
with tens of millions of files, were never accessed. The large
addressing window tests additionally place data in the last AG and
measure the on-disk physical location above 16 TiB (not simply a
large logical device or sparse file size).

The open-unlink.c probe tests the known open-final-link limitation.
Its "guard" mode is intentionally a *negative* compatibility test:
FreeBSD must reject final unlink or rename-over-open with EBUSY and
leave the file, descriptor, link count and data valid, then permit
ordinary retirement after close. Nonfinal hard-link removal must
work while the inode is open. The same probe's "posix" mode is the
future acceptance test, exercised under Linux: remove the name
while open, keep old descriptors alive with nlink zero, recreate a
name with a new inode number, write through the old descriptor
without changing the new file, and replace an open destination.
A successful guard test does not mean POSIX open-unlink is implemented.

## Reproducing the tests

Use prepared matching FreeBSD sysroots and the Debian QEMU test
environment documented in tests/v4trim/lab/env.example. Set ROOT,
WORK, D, BUSYBOX, LINUX_MODULES, LINUX_KERNEL and RSYNC_BUILD to
the isolated test setup. The compiler builds need a normal workspace
with adequate storage; run the image tests on a filesystem that can
sparsely represent the large capacities and supports xfs_repair's
512-byte-aligned direct I/O. Only use fresh private work directories.
Keep the generated test binaries and modules in the corresponding
window-14.5/window-15.2 directories.

```sh
bash "$ROOT/tests/dev14.2/build.sh"
bash "$ROOT/tests/dev14.5/build.sh"
bash "$ROOT/tests/dev14.6/build.sh"
bash "$ROOT/tests/dev14.7/build.sh"

bash "$ROOT/tests/dev14.7/run-rmap.sh"
bash "$ROOT/tests/dev14.7/run-sparse-matrix.sh" 20tb 20tib v5
bash "$ROOT/tests/dev14.7/run-open-unlink.sh" v4 14.5
bash "$ROOT/tests/dev14.7/run-open-unlink.sh" v4 15.2
bash "$ROOT/tests/dev14.7/run-open-unlink.sh" v5 14.5
bash "$ROOT/tests/dev14.7/run-open-unlink.sh" v5 15.2
```

For the previous addressing and diagnostic recovery exercises,
refer to tests/dev14.2 and tests/dev14.5; for closed BMAP retirement
and directory reclamation, see tests/dev14.6. A diagnostic
stopcommit module must never be installed; build it separately.

## Remaining scope restrictions

The write implementation remains bounded: arbitrary independent
RMAP paths, arbitrary-height flattened retirement, all AGFL reserve
return paths, independent INOBT/FINOBT promotion/merge, sparse
inode chunks, overlapping/shared-data mappings, populated attribute
forks and unrestricted BNO/CNT tree mutations are not complete.
This change does not globally repair stale RMAP records in untouched
leaves and does not generalize non-AG owners. Returning a metadata
block when the available staging window is full or the selected
range falls outside the supported ordered append path can still
return an error rather than altering the volume unsafely.

The final-link unlink of an open file and replacement of an open
destination still require a persistent Linux-compatible AGI unlinked
list, atomic link-count and namespace updates, last-reference
retirement, safe vnode lifecycle and recovery of pending orphans
after a crash. A volatile list or immediately recycling a live
inode would not provide the required safety. General directory
tree compaction, arbitrary cross-AG punches, all DA Leaf1 shrink
and all journal replay boundaries also remain open. Linux replay
of a FreeBSD-generated COMMIT is not equivalent to general FreeBSD
replay of arbitrary Linux transactions and deferred operations.

No production data, full 20 TB transfer, 100-million-file
population, or full Linux parity is claimed. A clean offline
metadata check alone does not establish data integrity.
