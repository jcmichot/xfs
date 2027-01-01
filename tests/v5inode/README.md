# High-numbered V5 inodes and independent inode trees

**ALPHA. Disposable regular images in isolated virtual machines only.
Never run the guest scripts on a host or attach real disks.**

## Changes

Linux inode numbers encode the allocation group and the AG-relative
inode number. They are distinct from linear byte offsets. The V5
namespace writer now retains the entire 64-bit inode number in inode
creation, directories and selected rename/move paths. In an XFS
shortform directory, a nonzero i8count selects 8-byte inode fields for
the parent and all entries; i8count itself counts only inode numbers
greater than UINT32_MAX, including the parent. The `shortform.inc`
implementation validates the old fork and rebuilds it with the correct
field widths, retaining existing directory offsets and an empty
attribute fork. It does not silently truncate inode numbers.

The independent single-root inode-tree path validates that each
non-full INOBT chunk appears in FINOBT and that full chunks do not.
The two trees need not contain the same number of records. Allocation,
release and chunk growth stage the corresponding metadata changes
together. The existing paired path is retained for supported deep
layouts, but is not a general independent multilevel writer.
An initially identical pair of leaf trees retains the existing
one-free-inode-per-chunk fallback until the independent path is needed.

## Test environment and fixtures

GENERIC amd64 FreeBSD 14.5 and 15.2 guests, QEMU TCG, matching kernel
source/header builds, Debian 13 xfsprogs 6.13.0 for independent
`xfs_repair -n -m 3200 -f` and xfs_db, Linux XFS mounts for
readback/replay. The explicit-AG fixtures were originally created by
Linux; see [geometry and seed](../v5geometry/README.md).

| Case | Image bytes | AG count | Last AG | First new file, intermediate build |
|---|---:|---:|---:|---:|
| FreeBSD 14.5 | 20000000000000 | 23 | 22 | 47244640392 |
| FreeBSD 15.2 | 21990232555520 | 29 | 28 | 60129542280 |

All fixtures use 4 KiB blocks, 512-byte sectors and 512-byte inodes.
The new file's physical block maps place it in the last AG at relative
blocks 24 and 25, beyond 16 TiB. The file also has a sparse logical
write beyond 16 TiB. The default-geometry regression additionally
covers both capacities on each kernel, using Linux-created images.

## Namespace test

`high-inodes.c` creates 80 files with long names per image, checks
64-bit inode numbers, tags, high sparse offsets, early rename and
unlink, directory creation, removal of an empty directory, and parent
lookup. It verifies all retained names and data after FreeBSD RO
remount and a separate Linux RO mount. The intermediate inode build
passed on both kernels, with independent xfs_repair checks.
The first attempt created all 80 files but failed a rename after the
directory promoted to Leaf1; both images were clean offline. Its
transcripts are retained in `results/namespace-initial`.
The successful test moves the rename and unlink before that promotion,
so this is not qualification of arbitrary Leaf1 rename/move. The
subsequent final-module inode tests are reported separately below.

## Independent FINOBT tests on the final module

The Linux seed adds 44 zero-length files to each successful namespace
fixture. Before the new test there are two INOBT records for 128 inodes,
one of them full. The sole FINOBT record contains one free inode.
Each phase runs in a separate FreeBSD boot, then unmounts and shuts down
before Debian repair and xfs_db inspection.

| Phase | Total inodes | Free inodes | INOBT records | FINOBT records |
|---|---:|---:|---:|---:|
| Before | 128 | 1 | 2 | 1 |
| Claim last free inode | 128 | 0 | 2 | 0 |
| Delete existing Linux file | 128 | 1 | 2 | 1 |
| Reuse the freed inode number | 128 | 0 | 2 | 0 |
| Allocate a new 64-inode chunk | 192 | 63 | 3 | 1 |

All four phases pass on both kernels (eight independent final-module
offline checks); xfs_db confirms root CRCs and record bitmaps. The
recycle phase verifies the exact inode number released in the prior
phase. In the final phase Linux independently mounts the image RO and
verifies the three newly created files and the absence of the removed
file. Logs are in `results/independent`. This exercises inode
creation and deletion in the final AG on both capacities. General
multi-level independent inode trees, sparse chunks and full chunk
reclamation remain open.

## High-inode creation replay

On separate pristine Linux-seeded copies the final fault-injection
modules stop after the durable layout COMMIT and before home writes
for a new shortform directory entry and newly allocated inode. The
FreeBSD create returns EIO as expected. A separate Linux guest mounts
the clone read-write, replays the log, verifies the zero-length file
and the inode number (47244640392 / 60129542280), and unmounts.
Both independent offline repair checks pass. This qualifies this
specific post-COMMIT transition, not general native recovery of Linux
logs or arbitrary partial transaction writes.

The first harness attempt used a command unavailable in the minimal
FreeBSD guest; the COMMIT-count guard rejected that attempt. These
logs are retained under `results/high-fault/harness-first` and are
not counted as successful tests. The corrected test uses shell file
creation and verifies the durable COMMIT marker. See `results/high-fault`.

## Regression and reproduction

- `results/regression-v4`: four normal and four post-COMMIT
  fault cases, 20 TB and 20 TiB on both kernels, 1050-file allocator and
  namespace workload, final-AG physical checks and Linux readback.
- `results/regression-v5`: four normal Linux default-geometry
  cases, both capacities and kernels, 55 payloads per image, sparse,
  overwrite, append, shrink and extend operations and Linux readback.
- `results/regression-newfs`: native FreeBSD V5 formatter
  regression on both kernels, 2 GiB + 32 MiB and 20 TiB + 32 MiB.
- `results/build-hashes.txt` distinguishes final normal,
  final fault-injection and intermediate namespace binaries.
- See [deep shrink](../v5shrink/README.md) for the final-module BMAP
  and RMAP reclamation workload.

Guest test sources are in this directory; the laboratory commands
are in `lab/` for audit and adaptation. They depend on the
existing disposable-image QEMU harness in
`../freespace/guests.sh`, matching unpacked FreeBSD trees,
Debian kernel/modules, busybox, genisoimage, Clang/LLD and xfsprogs.
The recorded paths, environment variables and image names are lab-local,
not a portable installation or a host-side script. Use new sparse
regular image files, boot isolated guests with no physical disks or
network, and verify all input image paths before running. The tests
must never be pointed at real devices or the only copy of a filesystem.
