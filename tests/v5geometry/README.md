# V5 non-power-of-two AG geometry and Linux inode compatibility

**ALPHA. Use only disposable regular images inside isolated guests.**
This historical report records dev9, following the dev8 V4 tree and V5 formatter work.
See [high-inode tests](../v5inode/README.md) and [deep truncation tests](../v5shrink/README.md) for dev10 extensions.

## On-disk address spaces

XFS filesystem-block pointers are bit-packed, not linear sector numbers:

- `encoded_block = (allocation_group << ag_block_log) | relative_block`
- `physical_block = allocation_group * ag_blocks + relative_block`
- `disk_sector = physical_block * (block_size / 512)`

For non-power-of-two nominal AG sizes the first two numbers differ.
Check both the AG number and relative block, and the actual total
filesystem length (the final AG can be shorter). A data extent must
remain inside one AG. In `src/xfs.c`, `physical()`, `encoded_fsb()`,
`extent_physical()`, and `extent_store()` centralize the conversions.
An extent retains a 52-bit encoded starting block, a logical offset,
state and length. Inode journal items use the four-block cluster base in
linear 512-byte sectors; that cluster alignment is relative to the AG.

The changes cover allocation, BMAP insertion and redistribution,
sibling links, directory allocation and deallocation, reverse mapping,
CoW and selected transaction/replay addresses. The older code is not
universally capable of every layout even when the addresses are valid.
The V5 writable mount feature and sector-size checks remain in force;
a non-power-of-two nominal AG is no longer itself a reason for refusal.

## Data-fork capacity

Linux seeded V5 files have an empty attribute fork and data-fork offset
24 (192 bytes), accommodating 12 inline extents, not a full 336-byte
data fork. The intermediate geometry build refused the 13th extent
with ENOSPC, despite remaining space. `results/fork-refusal` preserves
the failure and clean offline checks. The corrected BMAP writer uses
the actual fork length for inline capacity, root capacity, child
pointer positions, and zeroing; it does not overwrite the attribute
fork. Root promotion and truncation back to inline extents use those
same capacities. This is not qualification of arbitrary non-empty
attribute forks.

## Test environments and geometry

- GENERIC amd64 FreeBSD 14.5 and 15.2 guests, QEMU TCG.
- Debian 13 xfsprogs 6.13.0 for independent mkfs, xfs_db, and
  `xfs_repair -n -m 3200 -f` with guests shut down.
- Independent Linux XFS mounts for all the listed readbacks, and
  read-write mount/replay only for separately cloned fault images.
- All submitted storage was sparse, disposable regular image files.

| Linux-created V5 fixture | Image bytes | Nominal AG blocks | AG count | Last AG |
|---|---:|---:|---:|---:|
| Default 20 TB | 20000000000000 | 268435455 | 19 | 18 |
| Default 20 TiB | 21990232555520 | 268435455 | 20 | 19 |
| Explicit 20 TB | 20000000000000 | 212296196 | 23 | 22 |
| Explicit 20 TiB | 21990232555520 | 185127901 | 29 | 28 |

All have 4096-byte blocks, 512-byte sectors and 512-byte inodes,
rmapbt, reflink, sparse inodes, bigtime, inobtcount, nrext64, and
an internal version-2 64 MiB log. Exact mkfs outputs are in the
results directories. Linux mkfs omitted 20 trailing 4096-byte
blocks for the default 20 TiB image. Explicit AG counts retain the
full capacity. The AG sizes in this table are not driver ceilings.

## Executed qualification

| Workload | Scope | Results |
|---|---|---|
| Linux default geometry; 55 payloads per image, create, overwrite, append, shrink and extend, sparse writes and allocation across AGs | Both capacities, both kernels | final-default |
| V5 explicit AG counts; existing Linux files extended to 601 separated extents, overwrite, append, separate 41-extent file shrunk to two inline extents and extended with holes | Both capacities, both kernels | geometry |
| Extend preceding V5 file to 3501 separated extents, promote inode root to level 2, readback and physical checks | 20 TB on 14.5, 20 TiB on 15.2 | deep |
| V5 COMMIT durable, before home writes, then Linux replay and check bytes | Both explicit geometries, both kernels | fault |
| V4 final-AG allocator, directories and 1050 files each; normal and independent post-COMMIT cases | Both capacities, both kernels | v4 |
| Native V5 format, 2 GiB + 32 MiB and 20 TiB + 32 MiB, RW exercise and Linux readback | Both sizes, both kernels | native-v5 |

The default-geometry exercise verifies all 55 payloads per image,
in 16 AGs (20 TB) or 17 AGs (20 TiB). Selected physical byte
addresses in the last AG are 19791209279488 and 20890720903168.

For the explicit-AG cases, `seed.c` forces Linux to create the
directory and three files in the final AG, and `geometry.c` checks
and modifies those files on FreeBSD. Their inode numbers start at
47244640385 and 60129542273, respectively, and their data lies above
physical 16 TiB. The test writes logical offsets above 16 TiB, checks
every tag and sampled holes, overwrites a middle record, appends, and
verifies the separate truncate file. `deep-growth.c` extends the
fragmented file to 3501 records; xfs_db confirms a level-2 inode root
with one child, 3516 accounted filesystem blocks, and the preserved
fork offset of 24. The 601-record cases have level-1 inode roots with
three leaf pointers. Independent physical checks decode the exact
AG-relative startblocks in xfs_db, then check data in the image.
`physical.py` checks all 603 records per normal geometry image and
3503 in each deep image, plus two records in each recovered fault
image. This also distinguishes a correct logical read from accidentally
using an encoded pointer for physical disk I/O.

For V4, the regression preserves the dev8 fixtures (19 AGs in the
decimal image, 32 in the binary image). The final AG is above 16 TiB.
The normal cases check 1050 files and last-AG physical bytes. The
fault cases use the separate stopcommit module and Linux replay.
The V4 free-space and directory workloads are documented in
[tests/freespace](../freespace/README.md) and
[tests/v4growth](../v4growth/README.md).

The native formatter regression uses the exact requested file sizes,
retains the 8192-block short final AG on both sizes and kernels, and
checks all 55 large-image payloads in 55 different AGs. For the
20 TiB + 32 MiB native image, a selected physical byte address is
21990232604672 in AG 80.

The previous `results/default` geometry check ran before the
data-fork correction; `results/final-default` is the repeat with
the delivered build. Normal tests, including the deep V5 and V4
regression, use the delivered normal modules. Fault-injection modules
use the same source with the fault test option enabled and are
not included in bin/. All offline checks listed as successful
returned exit status zero (26 checks across the final normal and fault
scenarios, including the two deeper checks on already verified geometry
images). The logs and independent readbacks remain
available. Build identities are in `results/build-hashes.txt`.

## Reproduction and safeguards

`lab/` contains the host runner scripts used in this development
environment. They expect a prepared QEMU lab, not a real host's disks:
`D/vm14.5` and `D/vm15.2` are FreeBSD base trees; corresponding
kernel headers and userland libraries are used to compile module and
guest programs. `root` points to this checkout, `here` initially to
`tests/freespace`. Set `LINUX_MODULES`, `LINUX_KERNEL`, `BUSYBOX`,
`PATH` and dynamic library search paths to the Debian 13 lab tools.
`dev9-dir` contains the disposable lab directory, and
`<version>-normal.out` and `<version>-fault.out` contain the build
directories. The shared harness `tests/freespace/guests.sh` builds
bootable test ISOs and only attaches regular named fixture files.
The host scripts require these inputs; they do not provision FreeBSD
or Debian from scratch.

Create fresh V5 sparse files of the byte sizes above (never existing
devices), then use `mkfs.xfs -f -m crc=1,rmapbt=1,reflink=1 -l size=64m`,
adding `-d agcount=23` or `-d agcount=29` for the seeded explicit
geometries. Use `run-dev9-seed` with a statically compiled Linux
`seed` program. Clone the seed images separately for each kernel,
normal and fault case, using a sparse-aware copy, and stage the
corresponding statically compiled `geometry.c` or `deep-growth.c`
as exercise in each guest build directory. The deep case starts from
the successfully completed 601-record image. See the scripts and
prior free-space report for exact staging and guest commands.

Do not boot or execute guest scripts on a physical host. The scripts
check for the /XFS_DISPOSABLE_GUEST marker and use only deliberately
attached virtual drives. Run Linux readback only after FreeBSD has
unmounted and exited; do not check or repair a mounted filesystem.

## Remaining compatibility gaps

These tests demonstrate specific large geometries, not universal V4
or V5 parity. V5 inode creation above UINT32_MAX is still restricted,
and further cross-AG allocation, BMAP merging and complete deep
deallocation, directory mutation, RMAP/INOBT/FINOBT, additional sector
and feature configurations, and general journal replay need work.
The recovery results establish Linux replay of emitted transactions,
not FreeBSD replay of every Linux log or partially applied transaction.
Native xfs_repair is unchanged from dev7; see its separate GEOM report.

No performance measurements, real disks, production data or GitHub
writes. Never use this alpha with valuable data.
