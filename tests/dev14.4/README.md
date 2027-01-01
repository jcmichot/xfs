# Real rsync, V4 directory moves and V5 DA allocation — alpha.0.2-dev14.4

**ALPHA. Disposable images in isolated VMs only. No guarantee of data
integrity or recoverability; never use on production storage.**

## Base and changes

Base: the saved dev14.3 archive, SHA256
`00ea5cf1824d852974acbdfb8e882ce89cfcf469a4a248dd9b776283ff19e92b`.
All dev14, dev14.1, dev14.2 and dev14.3 source changes and the previous
validation evidence are retained. The merge of dev12.4/dev13 was not
repeated. In particular, dev14.2 already contains the V4 multi-extent
preallocation, hole and BMAP-boundary fixes. No change to the disk
format, native newfs_xfs source or native xfs_repair source.

### V4 namespace

- Support moving a directory between different parents, including
  shortform, DIR2 block, Leaf1, node and BMAP-backed children. Follow
  dotdot through the supported parent layouts, detecting malformed
  cycles with constant memory instead of an artificial depth limit.
- Stage the name deletion and insertion, dotdot update, parent link
  counts, source ctime and supported replacement's inode retirement
  in one existing V4 journal transaction.
- Recalculate shortform 32-/64-bit inode widths when the parent inode
  number crosses the 32-bit boundary. If the wider fields do not fit,
  promote to a normal one-block DIR2 representation while preserving
  the logical directory entry offsets and mtime.
- Support replacement of an empty shortform directory in the same or
  different parent. Refuse nonempty replacement and inappropriate
  directory/file replacement.

### V5 allocation

Real rsync against Linux-created V5 initially exposed three distinct
capacity/profile issues which were not exercised by dev14.1's pax
regression:

1. AG0 had 6,528 allocated inode slots and no free slots. Its Linux
   RMAP tree was already internal. Creating a small regular file
   failed at entry 16 with EOPNOTSUPP. The inode allocator now tries
   other AGs on pre-commit ENOSPC/EOPNOTSUPP from the allocator,
   discarding private staging buffers. An I/O or checksum error or a
   failed commit does not trigger a retry. The preferred-AG heuristic
   is advisory.
2. The first directory then promoted to a multi-leaf DA node, but at
   entry 494 it needed a new data page in a deep RMAP tree. The
   single-page DA allocator did not enable the recursive RMAP path.
   Enable it and finish any BMAP fork change before propagating RMAP
   keys, rather than mutating the reverse map after finalization.
3. The second archive-mode copy, preserving hard-link groups, had a
   more contiguous directory data fork. At entry 457, its Leaf1
   promotion needed two adjacent physical blocks in an AG with an
   internal RMAP. Enable that path too, separating the distinct
   logical LeafN and XDF3 reverse-map owners before rm_finish().

The failed exploratory runs and clean offline checks are retained
under results/; they are not counted as successful copies. The final
normal modules passed complete fresh copies of the same fixture.

## Environment and true rsync

Normal amd64 modules and formatter strictly cross-built with Clang 19,
LLD, matching FreeBSD 14.5 and 15.2 kernel source, generated vnode
headers and userland. The FreeBSD guests actually ran the module (not
a host userspace simulation). Linux boots Debian 13 kernel
6.12.117+deb13-cloud-amd64. Offline mkfs.xfs, xfs_db, xfs_repair are
unmodified upstream xfsprogs 6.13.0 rebuilt on Debian 13.7 as documented
in tests/dev14.3/build-debian-tools.sh.

Upstream rsync 3.4.1 (protocol 32) was downloaded from
https://download.samba.org/pub/rsync/src/rsync-3.4.1.tar.gz and its
source archive SHA256 was verified:
`2924bcb3a1ed8b551fc101f740b9f0fe0a202b115027647cf69850d65fd88c52`.
No rsync source patch was applied. A matching FreeBSD userland
cross-build was made for each guest using the script
build-rsync.sh. These test builds use included popt/zlib and disable
optional ACLs, xattrs, iconv, external compression and checksum
libraries; the cross-configuration also disables socketpairs and
several optional features (see the actual rsync --version output).
This validates **local** real archive mode and hard-link preservation,
not SSH/network transfer, ACLs, extended attributes or hard links
to special files/symlinks in rsync itself. The filesystem's separate
hard-link-to-symlink tests are retained from dev14.3.

No rsync binary is included in this XFS source archive. Build rsync
from the verified upstream archive or use an equivalent native FreeBSD
package. No benchmark was run; normal rsync verbosity happens to
include individual transfer summaries.

## Workload

Start with Linux-created, Linux-populated XFS images. The existing
DA/BMAP-backed parent contains 6,500 original 180-character filenames
and 312 (V4) or 325 (V5) BMAP extents. Run 214 temporary-name renames
with and without replacements and across parent directory formats.

The actual upstream rsync commands are:

```sh
rsync -av  "$source/" "$destination/av/"
rsync -avH "$source/" "$destination/avH/"
rsync -avH --delete "$source/" "$destination/avH/"
rsync -aHni --checksum --delete "$source/" "$destination/avH/"
```

The source contains nested directories, an ordinary file and its hard
link, mode 0640, numeric owner/group 1234:2345, known mtime, a relative
symlink, a dangling symlink and a 1,023-byte remote symlink. Each copy
contains a further 800 distinct 92-byte filenames with independently
checked payloads. Update the regular file, change the dangling
symlink, replace its hard-link group, delete one long name and create
a new name. The final dry run must report no changes. Default -av is
checked to create separate inodes; -avH must preserve the shared inode.

The V4 directory test also moves each of the Linux-created block,
Leaf1, node and large BMAP-backed directories (including all their
original children) to another parent and back. Verify dotdot, inode
identity, parent nlink, no ancestor cycles, replacement of an empty
directory and rejection of a nonempty replacement. Move a nearly full
32-bit shortform directory into a parent beyond 32-bit inode space,
forcing a block promotion. In the final test verifier, fix the
directory mtime before this promotion and check it after moving back
and after remount. An initial 20 TiB/14.5 run predated this additional mtime assertion;
a fresh final-module run repeats the full workload with the assertion.

After a clean FreeBSD RO remount, independently boot Linux read-only
and Linux read-write, verify all expected contents again and create,
read and remove a marker on Linux. Check the superblock counters and
run offline xfs_repair -n after the FreeBSD and Linux RW workloads.

## Geometry

| Geometry | V4 production data/AG shape | V4 alternate shape | Linux V5 |
|---|---:|---:|---:|
| Data blocks, 4 KiB | 4,882,811,520 | 5,368,709,120 | 131,072 |
| Capacity | 19,999,995,985,920 bytes | 21,990,232,555,520 bytes | 512 MiB |
| Allocation groups | 19 | 32 | 4 |
| Nominal AG blocks | 268,435,455 | 167,772,160 | 32,768 |
| Inodes | 256 B | 512 B | 512 B |
| ftype | 0 | 1 | 1 |
| Sector | 512 B | 512 B | 512 B |
| Internal log v2 | 64 MiB | 64 MiB | 64 MiB |

V4 is formatted by Linux with crc=0 and the stated ftype. V5 has
CRC, FINOBT, sparse inode chunks, RMAPBT, BIGTIME and NREXT64, with
reflink disabled for this workload. No physical 20 TB disk was used;
large capacities are sparse regular files. The 20 TB data/AG geometry
matches the reported production volume but not its 521,728-block
internal log, AG fullness, allocation-tree fragmentation or 85–109
million live files. The prior million-name tests and other geometry
tests remain in the archive; this is not production-volume validation.

## Final normal-module results

All results below use the final dev14.4 modules included in bin/.
The final 20 TiB/14.5 test was repeated from a fresh Linux-created
seed after adding the mtime assertion.

| Test geometry | FreeBSD 14.5 | FreeBSD 15.2 |
|---|---|---|
| V4 20 TB, 19 AG, 256-byte inodes, ftype=0 | PASS | PASS |
| V4 20 TiB, 32 AG, 512-byte inodes, ftype=1 | PASS | PASS |
| Linux V5, 512 MiB, 4 AG, 325-extent existing directory | PASS | PASS |

For all six geometry/release combinations: 214 temporary-name renames,
real rsync -av, real rsync -avH, incremental -avH --delete, empty
checksum dry run, complete contents verified after FreeBSD RO
remount, independent Linux RO and RW readback, and clean
xfs_repair -n after FreeBSD and Linux RW. The Linux mark/write/remove
test leaves icount, ifree and fdblocks unchanged; both FreeBSD
releases also produce identical counters for each geometry:

| Geometry | icount | ifree | fdblocks |
|---|---:|---:|---:|
| V4 20 TB | 9,920 | 974 | 4,882,779,179 |
| V4 20 TiB | 10,752 | 1,782 | 5,368,675,983 |
| Linux V5 | 9,024 | 156 | 98,318 |

The new V4 directory moves, empty shortform replacement, rejection
of nonempty replacement and cycle attempts, and dotdot/nlink
checks pass on both V4 shapes and both releases. The directory
width transitions are 139 -> 4096 bytes (256-byte inode) and
366 -> 4096 bytes (512-byte inode). Directory mtime is preserved
across the promotion, return move and independent remount.

On V4, the last-AG namespace payload begins at physical byte
19,791,209,275,392 in AG18 for 20 TB, and 21,303,037,853,696 in AG31
for 20 TiB. These are independently calculated from xfs_db maps
using the actual non-power-of-two AG stride; both exceed 16 TiB.

On Linux-created V5 both FreeBSD builds independently copy the
800-name archive-mode directory into a 25-extent BMAP fork.
The hard-link-preserving copy ends with a five-extent fork, multiple
LeafN blocks and a free-space summary page. The two forms reproduce
the different reverse-map allocation paths that originally failed.
The source Linux directory retains its 6,500 original payloads.

### Preserved data-path and directory regressions

Separate final-build V4 fixtures repeat the dev14.2 preallocation
and BMAP-window tests on both 20 TB and 20 TiB shapes, both FreeBSD
releases. All four pass creation, overwrite, cross-extent writes,
append, truncate/regrow and sparse writes above 16 TiB, including
an unaligned write across a real BMAP leaf boundary. FreeBSD
RO remount, independent Linux readback and Debian repair pass.
The independent physical sample bytes are 19,791,209,451,553
(AG18) and 21,303,038,029,857 (AG31).

Two more copies of the Linux V5 seed repeat 16 subdirectory
creations, 16 same-parent renames and 32 cross-parent moves in
the large 325-extent directory, with dotdot, inode identity, link
count and payload checks. Both FreeBSD versions, Linux readback and
offline repair pass.

The final acceptance suite has 34 successful read-only Debian
xfs_repair checks, including Linux-replayed fault images, plus two
intentionally dirty-log checks before replay. The actual failed
exploratory V5 copies and their repair checks are excluded from the
34. During evidence-collection script editing, two host harness
invocations terminated after the guest's successful filesystem
workload/repair; the final Linux read/write checks were rerun
successfully with the fixed harness. See results/acceptance-summary.txt
and the per-guest logs. No new comparative benchmarks were performed.

## Native V5 large-volume regression

The final normal modules also exercise the eight requested operations
on separate native V5 images of 21,990,266,109,952 bytes (20 TiB plus
32 MiB), formatted by the FreeBSD newfs_xfs binary in each guest.
They have 81 AGs, including a short last AG, 4 KiB blocks and 512-byte
inodes. Both FreeBSD versions pass:

| Operation | FreeBSD 14.5 | FreeBSD 15.2 |
|---|---|---|
| Create a V5 filesystem with native newfs_xfs | PASS | PASS |
| Mount RW | PASS | PASS |
| Allocate across multiple AGs (55 verified) | PASS | PASS |
| Create a regular file | PASS | PASS |
| Overwrite existing data across the old EOF | PASS | PASS |
| Append/extend | PASS | PASS |
| Truncate then extend with zero-filled region | PASS | PASS |
| Write sparse data at a logical offset above 16 TiB | PASS | PASS |
| FreeBSD RO remount and independent Linux readback | PASS | PASS |
| Offline Debian 13 xfs_repair -n after format and write | PASS | PASS |

All 55 allocation-group payloads are independently mapped and read.
The last-AG payload (/g18, AG80) starts at physical byte
21,990,232,604,672. The final sparse and truncated file is read and
checked by Linux as well as FreeBSD. This is coverage of the specific
test operations, not a declaration of complete V5 geometry or feature
parity.

## V4 durable directory-move journal

Separate **diagnostic** modules and disposable 512 MiB Linux V4 images:
for each FreeBSD release, prepare a block-format moved child and an empty
shortform replacement, stop after the durable COMMIT and before home
metadata writes, and verify the dirty journal with offline xfs_repair
-n (expected nonzero). Boot Debian Linux RW to replay its own journal,
then check source/destination names, preserved payloads, dotdot, and
parent link counts. Both tests reach DIRECTORY_REPLAY_OK and then
pass xfs_repair -n with status 0. No diagnostic module is shipped as a
normal binary. This tests that specific legacy transaction and Linux's
recovery—not general FreeBSD recovery of every Linux log item.

## Reproduce

Use the prepared environment described by tests/v4trim/lab/env.example
with the matching FreeBSD sysroots, Debian kernel/modules and genuine
xfsprogs. WORK must be a new private sparse-capable workspace, on a
filesystem supporting regular files larger than 20 TiB.

```sh
export ROOT=/path/to/extracted/xfs-FreeBSD-alpha.0.2-dev14.4
export WORK=/path/to/empty/private-work-directory
export RSYNC_BUILD=/path/to/private-rsync-build-directory
bash "$ROOT/tests/dev14.4/build-rsync.sh"
bash "$ROOT/tests/dev14.4/build.sh"
bash "$ROOT/tests/dev14.4/run-matrix.sh"
```

The matrix script collects the same individually executed workloads;
the individual normal and fault commands, not a single monolithic
invocation of run-matrix.sh, were used for this release. The normal
runners never mount the XFS images on the host. A test
fixture marker within the guest is required before manipulating test
paths. Only regular sparse files are attached as the guest's data disk;
do not change these paths to physical devices.

For each fault build (14.5 or 15.2), use a **separate empty** WORK and
run:

```sh
bash "$ROOT/tests/dev14.4/build-fault-dir.sh" 14.5
bash "$ROOT/tests/dev14.4/run-fault-dir.sh" directory 14.5
```

## Remaining limitations

This version is still alpha. It does not claim that arbitrary
Linux-created volumes can be safely mounted read-write. V4 still
requires its explicit `rw,v4write` experimental option, clean internal
log v2, compatible feature flags, the stated block/sector/inode
geometries, and privileged namespace writes. Final indexed-directory
rmdir, replacement of an indexed empty directory, open last-link
retirement, general BMAP final retirement, complete reclamation of DA
blocks and inode chunks, arbitrary-data-geometry writes, unrestricted
deep allocation-tree mutations, and complete crash recovery in
FreeBSD remain open. V5 directory replacement and nonlocal child
moves are still restricted. The V5 fallback searches all available AGs
only for the tested pre-commit inode allocation failures; not all
deep trees or mixed-AG data allocation failures are handled. Arbitrary
Linux feature combinations, reflink/CoW, quota and realtime cases are
not qualified by this workload.

The actual rsync fixture is local and bounded. Large-data transfers,
sparse-preserving rsync, a fresh copy of the complete million-file
directory, multiple concurrent rsync clients, network transfers,
arbitrary xattrs/ACLs and the production volume's fullness and
fragmentation are not part of this test. All evidence belongs to
disposable images, not physical disks or production mounts. No
GitHub repository has been written.

