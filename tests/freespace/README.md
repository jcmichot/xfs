# V4 free-space BNO/CNT tree updates

Historical dev6 results. Current kernel regression and allocator refill tests
are in [tests/v4growth](../v4growth/README.md). The dev7 native repair binary and new GEOM tests
are recorded in [tests/geom](../geom/README.md).
**Private alpha, disposable images only.**
The V4 free-space allocator now walks both legacy short-pointer trees,
selects an extent by size, updates both indexes, coalesces returned extents,
propagates changes up the selected paths, splits full nodes, redistributes
or merges adjacent nodes under one parent, and can collapse a root.
AGFL blocks are staged with the AGF and both trees. Allocation retries use
transaction savepoints so a partially attempted allocation cannot be
committed as a side effect of choosing another AG.

## Executed tests

Linux created 20 TB (19 AGs, final AG 18, ftype off, 256-byte inodes)
and 20 TiB (32 AGs, final AG 31, ftype on, 512-byte inodes) V4 images.
Linux preallocated the anchor file in the final AG, punched 1,300 holes,
and unmounted cleanly. The BNO and CNT trees had two levels, three leaf
blocks and an internal root. See maps.txt for the before/after AG headers.

Both FreeBSD 14.5 and 15.2 GENERIC amd64 kernels ran in QEMU TCG.
Each guest processed 1,050 files in the last AG of both images, including
creation, overwrites, growth and sparse/truncate checks, then unmounted,
mounted read-only, and verified the files. Both trees shrank from six
non-root btree blocks combined to four and AGFL grew from eight to ten.
All four resulting sparse images passed Debian 13 xfs_repair 6.13.0 -n.
The outputs, seed and guest scripts are included. No physical devices
or production data were used. No benchmarks were run.

## Restrictions
This is not full Linux compatibility. Recursive splits and root collapse
are implemented but not yet qualified on deeper free-space trees. Merge
across distinct parents and automatic AGFL replenishment are not supported;
allocation can fail when the journal transaction or AGFL reserve is exhausted.
The current V4 write path still restricts sector/block/inode geometries,
directory tree depth, feature sets and log recovery. The prior test
directories are historical, not claims of a fresh regression run.

Two independent clones per FreeBSD version were also interrupted after
the block-allocation COMMIT became durable but before home writes. Linux
replayed the journal, read back HIGH at offset 8192 in the existing
file and verified the anchor still exists. All four replayed images
passed Debian 13 xfs_repair -n. The normal images were additionally
mounted read-only under Linux and the complete 1,050-name workload
was read back. The associated guest transcripts and offline checks
are included.

Independent physical.py checks actual data blocks of the last created
file in the final AG, at physical offsets beyond 16 TiB (AG 18 / AG 31),
with both 20 TB and 20 TiB geometries. The test verifies both the
initial tag and the high-offset sparse-file tail.

### V5 regression of the same kernel binaries
On both releases, an isolated 2 GiB image and one large native-
formatted V5 image (20 TB on 14.5, 20 TiB on 15.2), and an isolated
Linux-created V5 image with rmapbt=1 and reflink=1 (20 TiB on
14.5, 20 TB on 15.2) passed the existing exercise workload:
native format (when applicable), RW mount, file creation and overwrite,
append, truncate/zero growth, sparse write above logical 16 TiB,
55 files, and clean unmount. All six offline Debian checks returned 0.
The large images also passed independent mapcheck.py checks of 55
payloads in 55 distinct AGs including the last AG.
An earlier multi-drive regression stalled in the lab and was stopped
without a result; the incomplete transcripts are retained. The isolated
replacement runs passed; the reason for the multi-drive stall is not
established.
