# Large V4 BMAP growth, free-space reserves and V5 geometry

This report records dev8. The non-power-of-two V5 RW refusal described
here was addressed in dev9; see [the later geometry tests](../v5geometry/README.md).

**Private alpha: disposable virtual images only.** No physical storage,
production data, performance measurements or remote repository writes.

## Implementation and invariants

- `src/v4space.inc`: the legacy BNO (by block number) and CNT (by extent
  length) trees jointly index free extents. Refill the allocation-group
  free list (AGFL) from the smallest free extent with an in-transaction
  pair update. If shortened in place, the BNO start key remains unchanged
  and the first CNT extent remains the smallest. A one-block extent is
  removed from both trees. AGF freeblks decreases and flcount increases;
  the global free-block count is unchanged by the transfer. Reclaimed
  free-space tree pages can also return to AGFL. Preserve space for the
  original request and abort or restore the transaction on an error.
- `src/v4bmap.inc`: remember the path from the inode root to the leaf,
  split the target leaf and any full ancestor, maintain sibling links
  and propagate the first logical key, grow the inode root when needed,
  and account for external metadata blocks in the inode. The current
  depth bound is nine, not an assertion that all depths have been tested.
- `src/legacy.inc`, `src/write.inc`: select the path writer before
  the small-tree rebuild reaches its limits. Permit initialized extents
  only within EOF, but accept valid unwritten extents beyond EOF.
  Permit the ordinary PREALLOC inode flag for supported V4 writes;
  immutable, append-only and other special inode flags remain gated.
- `src/newfs_xfs.c`: use explicit geometry variables and endian / CRC
  helper parameters. Retain the final AG if it is at least 4096 blocks
  (16 MiB for this formatter's 4096-byte blocks). Report omitted tail
  blocks for smaller AGs; do not silently claim the missing capacity.
- The V4 transaction staging limit increases from 24 to 48 buffers.
  This is a fixed budget, not general unbounded transaction support.

## Source maintenance

Names in the new paths distinguish units and representations:
`logical_block` is a data-fork offset, `physical_block` a linear block
on the image, and `leaf_pointer` / `external_pointer` an encoded XFS
filesystem block. `allocation_group` is an AG number; `group_base`
is its linear physical start. `by_start` and `by_length` are indexes
with different key orders. `free_blocks`, `global_free_blocks` and
`reserve_goal` intentionally track different accounting domains. The
formatter distinguishes `filesystem_blocks`, `ag_blocks`,
`ag_block_log` and `ag_count`. This is a staged readability change
rather than a global mechanical rename of already tested legacy code.
Keep explicit units in future names and document any conversion
between on-disk encoded pointers and linear offsets.

## Executed tests

Platform: GENERIC amd64 FreeBSD 14.5 and 15.2 in QEMU TCG.
Offline checker: Debian 13 xfsprogs 6.13.0, `xfs_repair -n -m 3200 -f`,
with the guest shut down before checking. Independent Linux guest
readback uses a Linux XFS mount after clean unmount (read-only except
explicit crash-recovery fixtures). Images are sparse regular files.
Physical offset checks use the actual AG geometry, not the encoded
XFS filesystem block number as a byte offset.

| Fixture | FreeBSD versions | Results directory |
|---|---|---|
| Linux V4 20 TB and 20 TiB; 1,050 files each, final AG, directory growth, readback and separate commit-stop tests | Both | first-agfl, final-matrix |
| Linux V4 20 TB and 20 TiB; 4,701 separated extents, inode root promoted, readback | Both | root-promotion, final-growth |
| Linux V4 20 TB (14.5), 20 TiB (15.2); 35,001 separated extents, external internal node split | One per version | internal |
| Linux V4 20 TB and 20 TiB; KEEP_SIZE preallocation beyond EOF, overwrite, append, shrink and zero growth | Both | prealloc |
| Native V5 2 GiB + 32 MiB and 20 TiB + 32 MiB; retain short final AG, writable exercise, readback | Both | v5-tail, final-v5 |
| Linux V5 20 TB and 20 TiB; 256 GiB AGs, rmapbt, reflink, nrext64, multi-AG exercise, readback | Both | v5-linux, final-v5linux |
| Linux V5 default nominal AG geometry (268435455 blocks); expected RW refusal | Both (20 TB) | v5-default-geometry-refusal |

V4 decimal fixtures use 20,000,000,000,000 bytes, 19 AGs, final AG 18,
256-byte inodes and ftype=0. Binary fixtures use 21,990,232,555,520 bytes,
32 AGs, final AG 31, 512-byte inodes and ftype=1. Both use 4 KiB
blocks and 512-byte sectors. The final AG starts above 16 TiB. The
seeded free-space indexes start with three leaves each under their
roots, AGFL count 8 and AGF btreeblks 6. In the repeated final-matrix
normal cases AGFL grows to 14 and btreeblks falls to 4, with both BNO
and CNT indexes remaining two levels deep. The physical checks validate
the last created file's data in the final AG. Separate fault builds
stop after durable COMMIT and before home writes; Linux replays each
log, checks the committed bytes and unmounts. All eight final-matrix
offline checks return zero.

The growth program writes 4,700 or 35,000 separated extents above
logical 16 TiB, then writes a new earliest record. It overwrites a
middle record, appends, shrinks two bytes and extends again. It checks
all record tags, the sampled intervening holes, file length and EOF
bytes, then repeats the readback after unmount both natively and under
Linux. Independent xfs_db reports and direct physical payload checks
confirm the BMAP placement. The 4,701-extent inode root has level 2
and one child; the 35,001-extent inode root has level 2 and two children
after splitting an external internal node. The latter file accounts
for 35,274 filesystem blocks. These tests are not proof for arbitrary
tree depths, metadata failures or deep whole-branch truncations.

The preallocation fixtures are seeded by Linux fallocate KEEP_SIZE:
existing size 4, an eight-block unwritten range at logical block 1 and
a sixteen-block unwritten range above logical 16 TiB. The test converts
part of the latter, verifies zero-filled edges, appends and then shrinks
a separate file to two bytes and extends it to 8192. Both native and
Linux readbacks and the four offline checks pass. The original
PREALLOC-flag write refusal was reproduced and corrected; its
transcripts are retained.

The V5 workloads use the existing large-volume exercise for V5
creation (native fixture only), RW mount, creation, overwrite, append,
truncate, sparse writes and allocation across AGs. In the 20 TiB +
32 MiB native image, AG 80 has exactly 8192 blocks. The selected file's
physical byte address is 21,990,232,604,672 in that AG on both
versions. Native and Linux verification cover 55 payloads in 55
different AGs. Host-side formatter dry runs verify the 16 MiB threshold
and warning for a 15 MiB omitted tail. Linux V5 images are separate
fresh fixtures; their geometry and features are recorded in the mkfs
logs, and 55 payloads are independently mapped per large image. These
fixtures use explicit mkfs.xfs -d agsize=256g, not default large-volume
geometry. An additional final-build test used Linux mkfs defaults,
which produced 268435455-block nominal AGs and correctly refused RW
mounts on both FreeBSD versions. Those refusal logs are retained;
non-power-of-two V5 AGs remain unsupported for RW mounts.

The final build's 24 offline checks (eight allocator/fault, four
BMAP promotion, four preallocation, four native V5 and four Linux V5)
all returned zero. Two additional intermediate-build deep internal
BMAP split checks also returned zero. Linux readback passed for all
these scenarios, including Linux log replay for the four fault clones.
The expected refusal of unsupported V5 geometry is not included in
these success counts.

## Build qualification

`results/build-hashes.txt` lists the SHA-256 of the normal and fault
modules and formatters at each development checkpoint; final binaries
are also listed in `binaries.sha256`. The first AGFL tests ran before
the BMAP changes; the initial root-promotion tests ran prior to
readability-only identifier changes; internal-node split and initial
V5 tests used the intermediate module before the PREALLOC flag gate
was corrected. The delivered module has the same formatter, BMAP
insertion and AGFL algorithms; the final flag gate permits valid V4
PREALLOC inodes. The final-matrix and preallocation suites exercise the
delivered normal build and, where specifically noted, the separate
fault-injection build. The final-growth and final-v5 results repeat
their respective scenarios with the delivered normal module. The
final-v5linux results repeat the explicit 256 GiB AG geometry. The
35,001-extent split was not rerun with the final flag-gate change.
The native repair executable and GEOM changes from dev7 are unchanged
and carry their separate historical test reports in tests/geom.

Initial dynamically linked growth test programs faulted at startup
before producing their test marker; those incomplete logs are retained.
The static guest programs were then built and all qualified growth
scenarios used those static executables. No bypass of a filesystem
integrity check was used.

## Reproduction

The guest scripts and test programs here supplement the earlier
`tests/freespace` fixture preparation, `tests/large` exercise,
`tools/recovery_init.py`, and `tools/recovery_init.sh` (see their
README files). Compile the C test programs with matching FreeBSD
userland headers and static libraries for the FreeBSD guests, and
with Debian headers for Linux. For example, inside a matching build
guest with this directory copied into it:

    cc -O2 -Wall -Wextra -static -o bmap-growth bmap-growth.c
    cc -O2 -Wall -Wextra -static -o prealloc-test prealloc-test.c

The Linux seed program uses fallocate and must be compiled on Linux.
All test guests require the marker /XFS_DISPOSABLE_GUEST. Never create
this marker on a real host or pass a physical disk to these tests.

`lab/` contains the host runner scripts used for the tests as an audit
trail, not an installation script. They require a separate prepared
lab with the prior freespace fixtures, matching FreeBSD GENERIC kernels
and userlands, Debian initramfs assets and the build outputs named
14.5-normal.out, 15.2-normal.out, and their fault equivalents. The
environment variables D, T, root, here, LINUX_MODULES, LINUX_KERNEL
and BUSYBOX refer to those disposable lab assets. Set these to the
appropriate local directories, and use only freshly created regular
files in the work directory referenced by dev8-dir. The base fixtures
come from tests/freespace/fixtures.sh plus its Linux seed workload.
Do not reuse the mutated output images as clean input fixtures.

## Remaining compatibility gaps

The V4 allocator still cannot perform every cross-parent free-space
tree merge or drain a surplus AGFL. The BMAP writer does not yet
reclaim or merge arbitrary deep branches; large truncation, extent
removal and complex preallocation combinations remain partial. More
geometry combinations, V4 directories, V5 feature profiles, online
administration and journal recovery require work. V4 logs generated
here for the specific fault scenario can be replayed by Linux; the
native module does not generally recover arbitrary dirty V4 logs.
Current V5 writable geometry and allocation restrictions remain;
native formatting is bounded by the fixed supported profile and 32
TiB. A zero exit from xfs_repair -n establishes only the tested metadata
consistency, not universal safety or Linux compatibility.
