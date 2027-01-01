# V5 deep BMAP truncation with RMAP reclamation

**ALPHA. Disposable regular images inside isolated guests only.**

## Scope and implementation

The V5 right-edge truncate path now trims suffix records and releases
their physical extents. When a requested EOF passes an entire leaf,
it first retains one record so merge/redistribution and parent updates
can keep valid references. A subsequent transaction continues toward
the requested EOF. As the tree contracts, obsolete nodes are retired;
the inode root can collapse and return to inline extents, preserving
the actual data-fork length. The vnode size is updated to the actual
completed EOF. An error after a committed transaction can therefore
leave a valid but partially truncated file. This is not an all-or-nothing
multi-transaction truncate guarantee.

For supported unshared RMAP layouts, the writer stages all leaves of
a height-two RMAP tree, enabling removal of data and BMAP metadata
mappings from different leaves. Retired RMAP tree blocks can become
AGFL entries: they are still AG-owned, but are available to subsequent
metadata allocations. The path is deliberately bounded to 48 leaves
and rejects overlapping reverse mappings, deeper trees, or situations
outside the supported log budget. Complete arbitrary-depth and
cross-parent RMAP balancing, returning AGFL reserves to the regular
free-space trees, general BMAP deletion, and direct unlink of a deep
BMAP file remain open.

## Executed regression

Starting with pristine Linux-seeded images (20 TB, 23 AGs on FreeBSD
14.5; 20 TiB, 29 AGs on FreeBSD 15.2), the final normal module grows the
existing `/last-ag/fragment` from one extent to 3501. Each
new extent is separated by a hole; the first sparse logical write is
beyond 16 TiB. All tags and sampled holes are checked. xfs_db confirms
a level-2 inode BMAP root and a data-fork offset of 24 (192 bytes).
After shutdown the first Debian 13 xfs_repair -n check passes.

A second native guest validates the contents, truncates to 601 extents,
verifies all remaining records and holes, truncates to 123 bytes,
extends to 8192 bytes and tests the zero-filled extension, and then
truncates to zero. After shutdown the second independent offline
check passes. Linux mounts the result RO and verifies both file size
and allocated blocks are zero.

| Quantity | Initial (both) | Grown (both) | Final (both) |
|---|---:|---:|---:|
| File extents | 1 | 3501 | 0 |
| Inode nblocks (filesystem blocks) | 1 | 3516 | 0 |
| Data fork offset (8-byte units) | 24 | 24 | 24 |
| Inode format | Extents | Btree | Extents |
| AGFL entries in final AG | 6 | Not recorded | 47 |
| Final AG RMAP height | 1 | Not recorded | 1 |

| Global free filesystem blocks | Initial | Grown | Final |
|---|---:|---:|---:|
| 20 TB / 14.5 | 4882795767 | 4882792252 | 4882795768 |
| 20 TiB / 15.2 | 5368692297 | 5368688782 | 5368692298 |

The global free-block count returns to its initial value plus the
initial one-block file on both fixtures. The 41 additional AGFL
entries represent internal RMAP metadata reclaimed to the freelist,
not 41 additional regular free-space extents. The regular AGF free
counter decreases by 40 due to that transfer. The earlier capture of
the RMAP field used an incorrect xfs_db field name; the original logs
retain that diagnostic and the corrected initial/final AGF reports
are saved separately. The grown AGF report was not captured.
Neither this test nor clean xfs_repair results imply general deep
tree safety or Linux equivalence.

The C workload is `deep-truncate.c`; see
`grow.sh`, `trim.sh`, the laboratory runner
`../v5inode/lab/run-dev10-trim` and archived results in
`results/`. Each of four guest/check boundaries passed using
the normal-module hashes in `../v5inode/results/build-hashes.txt`.
No real disks, benchmark or GitHub publication.
