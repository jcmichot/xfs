# Fragmented files on XFS V4 and V5

Private dev3 tests. Only use isolated guests with disposable regular file
images. All guest scripts require /XFS_DISPOSABLE_GUEST on the RAM or ISO
root. Never create the marker on a host. Never attach a real storage device.

## What ran

The same test matrix ran on FreeBSD 14.5-RELEASE and 15.2-RELEASE amd64
GENERIC under QEMU TCG. The native modules and programs were cross-built
with Clang 19 and LLD on Debian 13 using matching FreeBSD headers and sysroots.
Linux 6.12.117+deb13-cloud-amd64 prepared and checked the images. Debian 13
xfsprogs 6.13.0 checked each offline image with xfs_repair -n.

| Image | Layout | Results for both kernels |
|---|---|---|
| dec | V4, 20 TB, 256-byte inodes, ftype off | Last AG 18, short final AG, 590-extent source |
| bin | V4, 20 TiB, 512-byte inodes, ftype on | Last AG 31, 590-extent source |
| decdeep, bindeep | Linux extensions of separate V4 clones | 7189 to 7487 extents, 35 to 37 external BMAP blocks, level 2 |
| v5 | Linux V5, 20 TiB, rmapbt on, reflink off | 40 separated writes, remount and Linux readback |
| dec, bin, decdeep fault copies | V4 with stopcommit enabled | Linux replay of shallow growth, truncate to zero and deep growth |

The first 300 Linux writes produced 590 records including 290 unwritten
extents. The deep input had 3589 unwritten records. An initialized partial
write into an unwritten block must leave the other bytes zero. We checked
the data after remount and at the physical blocks decoded by xfs_db.
The test also builds a new 521-extent file with three leaves and shrinks
a separate 260-extent file back to two inline records. The deep test edits
the middle of a file and inserts 300 more sparse records above 16 TiB,
appends, shrinks the final block and checks zero fill after extending.
See maps.txt for physical positions, independent of logical file offsets.

The ten ordinary images were remounted read-only by Linux with norecovery.
The six fault images were mounted writable by Linux to replay durable
commits. A deliberate EIO in the fault transcript is expected. Logs from
the normal builds and the fault builds are separate. All 16 offline
checks returned zero. Warnings about regular-file host geometry are kept.
These checks do not qualify general replay or arbitrary power failures.

## Reproduction

1. Use a sparse-capable filesystem supporting files larger than 20 TiB.
   Run fixtures.sh under Debian 13. Use the printed private directory as
   the working directory for clone.py. All drives below are raw VirtIO
   files. Always power down a guest before the next step.
2. With dec and bin attached in order, run populate.sh in the isolated
   Debian guest. Run clone.py deepen on the host. Build linux-deep.c with
   gcc -O2 -Wall -static -o deep linux-deep.c, place it at /deep in the
   Debian guest and run deepen.sh with decdeep and bindeep attached.
   Confirm the allocation groups and two-level trees with physical.py,
   using before for the originals and deep-before for the deep inputs.
   Linux allocation can vary. The checks expect the layout described above.
3. Run clone.py guests. For each version V, run tests/legacy/cross-build.sh V
   from the project root using the sysroots described in tests/legacy.
   Install xfs.ko and frag at the guest root. Boot FreeBSD with dec-V,
   bin-V, v5-V, decdeep-V and bindeep-V in this order. Run native.sh and
   require DONE_FRAG. Check each offline output using
   `xfs_repair -n -m 3200 -f IMAGE`. Run physical.py IMAGE after or
   physical.py IMAGE deep-after on the four V4 results. Use Python 3 with
   assertions enabled. Check all five drives with linux-check.sh in a
   Debian guest with host-enforced read-only drives in the same order.
4. For the fault runs add fault as the second cross-build argument and
   install this separate module only inside the disposable guest. Attach
   dec-fault-V, bin-fault-V, a fresh unused V5 placeholder, decdeep-fault-V
   and bindeep-fault-V. Run fault.sh. Require three COMMIT messages and
   DONE_FAULT. In the Debian guest attach only dec-fault-V, bin-fault-V,
   decdeep-fault-V in that order. Run replay.sh. Require all three
   RECOVERED markers. After shutdown run the same offline check on each.
   Never force a dirty mount or erase a log. The shipped modules have
   fault injection disabled.

## Boundaries

The V4 update path requires clean v2 logs, explicit rw,v4write, 4 KiB
blocks and directory blocks, 512-byte sectors, 256- or 512-byte v2 inodes,
no active quotas, trusted metadata and root privileges. It accepts regular
files with one link, no active attribute fork and no special flags.
The small-tree path can rebuild up to seven leaves if the inode root and
transaction allow. A larger tree uses one branch at a time. Descent is
bounded to nine levels. Only levels one and two were exercised here.
A leaf can split when the parent has room. Changes requiring an internal
split, a new first separator, a deep merge or removal of an entire deep
branch remain unsupported. The AG space and inode allocators still require
single-level roots. Creation requires local DIR2 space and an existing
free inode. The transaction holds at most 12 metadata items. A large
request can have a committed prefix before an error. Images were sparse
and lightly populated. This is not a full-volume stress or endurance test.
Earlier tests/legacy and tests/large logs apply to their original builds.
