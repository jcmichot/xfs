# Linux V4 production-profile qualification

**ALPHA. Use only newly-created, disposable regular image files in
isolated, networkless virtual machines. Do not mount production disks,
including read-only. No production data was copied.**

## Exact geometry

The supplied Linux V4 superblock/geometry was used to define a fresh
image. This is a geometry and behavior reproduction, not a byte-for-byte
copy of an existing volume.

| Parameter | Value |
|---|---:|
| Image bytes | 19999995985920 |
| Data blocks | 4882811520 |
| Block / sector / inode bytes | 4096 / 512 / 256 |
| Nominal AG blocks | 268435455 |
| AG count / final AG | 19 / 18 |
| Final AG blocks | 50973330 |
| Inodes per block log / AG block log | 4 / 28 |
| Version after Linux attr2 initialization | 0xb4b4 |
| Features2 | 0xa |
| ftype / projid32bit / crc | 0 / 0 / 0 |
| Log start (encoded fsblock) | 2415919108 |
| Log blocks / version / stripe unit | 521728 / 2 / 1 |

Explicit nominal AG size is required: selecting 19 equally-sized AGs
alone gives a different size (256990080 blocks). This preliminary
fixture is not counted. The correct image is produced by
`fixtures.sh` (or its recorded laboratory equivalent), with enough
physical storage for the initialized 2038 MiB journal. The new
formatter initially sets version 0xb4a4, then Linux creates/removes a
user attribute and the feature version becomes 0xb4b4. The geometry
and initialized log match the supplied profile. Offline repair is
performed with Debian 13 xfsprogs 6.13.0 by
`xfs_repair -n -m 2800 -f` (for this image); the initial attempt with
a 1000 MiB repair budget was insufficient and is retained as a harness
diagnostic.

## Deep free-space trees and highly fragmented final AG

Linux creates directories through AG18, preallocates an unwritten
190 GiB anchor, punches 180,000 holes and creates a small data file in
AG18. The anchor is mostly unwritten, not 190 GiB of written test data.
After Linux unmounts and shuts down, xfs_repair -n passes. The actual
on-disk BNO and CNT trees both have height 3, with 711 combined non-root
btree blocks and a large number of fragmented free extents. Only the
free-space trees, not the on-disk INOBT, have three levels in this test.

Each FreeBSD guest creates 95 named files inside AG18, checks overwrites,
append, truncate/zero extension, fsync, a sparse logical offset greater
than 16 TiB, and readback after RO remount. Two distinct prefixes are
used sequentially on the same isolated image, with an offline
Debian repair check after each unmount/shutdown, then independent Linux
read-only readback. The physical maps place the selected data in AG18,
beyond 16 TiB. The INOBT gains actual aligned chunks. Both allocation
trees remain three levels.

Linux then claims 63 remaining unused inodes and reserves the largest
remaining contiguous range, without writing the data blocks. The
resulting fixture has the same critical conditions as the supplied
final-AG profile, albeit a smaller inode population and more total
free blocks.

| Final AG condition | Supplied reference | Synthetic image |
|---|---:|---:|
| Largest free extent (blocks) | 2 | 2 |
| Free AG-relative initialized inodes | 0 | 0 |
| Free blocks | 62677 | 269416 |
| BNOBT / CNTBT height | 2 / 2 | 3 / 3 |
| INOBT height | 2 | 1 |

In each FreeBSD guest a new file under the AG18 directory has its inode
allocated in AG0; the existing AG18 payload is extended with a
contiguous three-block write, physically allocated in AG0. Its
original data remains in AG18. Both cases pass Debian xfs_repair -n
and separate Linux readback. Physical xfs_db maps verify the allocation
rather than inferring it from a successful read.

## Exactly sized aligned allocation

Previously the V4 inode allocator requested twice the chunk size
minus one (7 blocks for a 4-block chunk), then freed the alignment
edges. This could reject an already aligned four-block range. The
revised code searches the length-ordered index for an aligned candidate,
allocates exactly the chunk size, and preserves any prefix/suffix in
the paired BNO/CNT trees. When AGFL is refilled for the aligned request,
it preserves the worst-case alignment headroom; when the longest extent
is smaller, the code avoids consuming that narrow candidate in
a refill. This is not arbitrary AGFL draining or cross-parent merging.

On the saturated fixture, Linux punches an interior four-block range
of an existing unwritten extent. The test verifies its physical
alignment and that it is the largest free extent, with AGI freecount 0.
FreeBSD creates 64 zero-length files in the exact new chunk, then
remounts RO and validates every inode number. The second kernel repeats
this after Linux punches a separate four-block range. The expected
first inode is computed from the verified AG-relative block and the
32-bit AG inode shift.

| Phase | First inode | Final AG initialized inodes | Free inodes | Longest free extent after (blocks) |
|---|---:|---:|---:|---:|
| Before aligned allocation | — | 256 | 0 | 2 |
| 14.5 | 77342966080 | 320 | 0 | 2 |
| 15.2 | 77410074944 | 384 | 0 | 2 |

Both offline checks and independent Linux readback pass.

## INOBT lookup at production scale

The mount-local V4 inode-chunk hint stores only an AG number and
AG-relative logical inode key, never a physical pointer or a cached
free bitmap. It can become stale after a rollback or tree mutation.
The next allocation revalidates the current path, low keys, upper bound,
leaf bitmap and AGI counters. A missing/full key falls back to the
complete sibling scan. The AGI newino field is a second advisory source
when the mount has no hint for that AG. The persistent AGI format is
unchanged.

The ASan/UBSan test in `../inobt/split.c` exercises the real module
lookup and insertion routines through in-memory I/O adapters. It models
78,128,768 initialized inode slots, 1,220,762 chunk records, 4,788 leaves
and 10 internal root children. The sole free inode is in the last
leaf, deliberately modeling a near-exhausted AG. A valid hint visits
three nodes; the stale-hint fallback visits 4,793 nodes including the
failed hint path and finds the same inode. These are deterministic
correctness assertions, not a throughput or timing benchmark.
No 78-million-inode physical disk population was created.

## Recovery

On the exact large-log synthetic image, both intermediate fault
modules stop after a durable allocation COMMIT and before the home
writes. The FreeBSD write returns EIO as expected. Linux independently
mounts each dirty image state, replays the journal, verifies the
three-block payload and unmounts. Both offline checks return zero.
The initial 14.5 harness expected close(2) to succeed after the
injected EIO, so it exited before the ordinary completion marker. The
actual COMMIT marker, expected write EIO, subsequent native Linux
replay/data check and offline repair are recorded; the harness now
accepts the expected close EIO as well. This qualifies those transactions,
not arbitrary Linux log recovery by the FreeBSD module.

## Full large-log cycle progression (final build)

The delivered 14.5 module performs 90,000 allocation/truncate pairs on
the exact saturated image, then remounts RO and verifies the empty
file. The recorded log cycle changes from 1 (head 41952) to 2 (head
908174); these positions are 512-byte basic blocks, not filesystem
blocks. The journal therefore crosses its physical end. Debian
xfs_repair -n and independent Linux readback both pass.

The delivered 15.2 module subsequently mounts this clean cycle-2 image,
verifies both earlier 95-file groups and both aligned-inode test groups,
and performs a new inode creation and three-block extension of the
AG18 payload. The offline physical map places the new extent at
AG0/block 28, data offset 112. The journal remains at cycle 2, head
908276. The offline repair passes.

The final 15.2 fault variant then stops after a durable cycle-2 COMMIT
and before home writes. Linux replays the journal, checks the expected
payload and unmounts. Independent Debian xfs_repair -n and subsequent
Linux read-only namespace/data verification pass. The three exact-image
final-build phases add three offline checks to the ordinary 16-check
matrix (19 final-build checks total). This tests the final build beyond
one complete physical journal traversal, not general log recovery.

## Build and evidence provenance

The initial normal/saturated/aligned, large-log fault and V5 default
geometry tests used the intermediate build with the new inode hint and
exact aligned allocations. A subsequent code review tightened the
AGFL alignment headroom preservation in the final build. Both build
hashes are retained; intermediate results must not be presented as
tests of the later binary. The V5 code path itself was unchanged.

The final builds also pass the normal and post-COMMIT fault regression
matrix (20 TB and 20 TiB on each kernel, eight offline checks), the
four Linux-created V5 default geometry checks and the four native V5
creation checks (2 GiB + 32 MiB / 20 TiB + 32 MiB on each kernel).
All 16 return zero under independent Debian 13 xfs_repair -n and
Linux readbacks pass. The native formatter and native GEOM repair
sources are unchanged from dev10.

The exact image is reused across sequential, independently checked
guest phases; these are not independent pristine clones of the 2 GiB
log. All routine checks use Debian 13 on unmounted regular image files,
with no modifying repair. The ordinary V4 regression matrix uses
separate clones of Linux fixtures. No production disk, comparison
benchmark or repository publication was performed.

Source and guest scripts in this directory plus the lab-specific
commands in `lab/` reproduce the test setup. The runner uses
`../freespace/guests.sh`, QEMU TCG, matching FreeBSD 14.5/15.2 sources
and userland roots, Debian Linux kernel/modules, busybox, genisoimage,
Clang/LLD, GCC and xfsprogs. Review the lab paths and variables and
create new sparse images. Never pass a device as an image. Keep the
disposable guest marker and all path/type guards. The logs and physical
maps are in `results/`. The profile does not validate production
volumes, arbitrary V4/V5 features, or arbitrary-depth inode tree
mutations on physical images.
