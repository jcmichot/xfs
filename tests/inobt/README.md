# Large V4 inode trees and V5 regression tests

**Private alpha for disposable images only. Data loss is possible.**
Only the host driver, build tools, offline verifiers and userland unit
test belong on a build host. The scripts that use guest device names
require a private RAM or ISO root. Never create their marker on a host.
Never attach a production disk or the only copy of a filesystem.

## What changed

Previously a full V4 INOBT root or a second level could force allocation
into another AG. The new path searches the existing leaves for a free bit.
When the AG runs out of inodes, it allocates an aligned chunk of 64,
updates the selected leaf and, if necessary, splits nodes up to the root.
Internal keys and AG-relative pointers are stored in separate arrays.
The AGI, superblock, space trees, inode and directory changes participate
in the same transaction. The new code checks the selected path, bitmap
counts, sibling links during traversal and free counts against the AGI.
It does not replace a full offline consistency check.

## Image matrix

The two amd64 GENERIC kernels, FreeBSD 14.5-RELEASE and 15.2-RELEASE,
ran under QEMU TCG. Debian 13 provided Linux 6.12.117+deb13-cloud-amd64
and xfsprogs 6.13.0. Clang 19 and LLD cross-built the modules and guest
programs with the corresponding kernel headers and userland sysroots.
The normal binaries are in bin/14.5 and bin/15.2. Fault builds are excluded.
The two capacities were 20,000,000,000,000 and 21,990,232,555,520 bytes.
Sparse backing files allow high addresses to be tested without filling
either volume.

| Fixture per FreeBSD version | Test | Images |
|---|---|---:|
| Linux V4, 20 TB, ftype off, 256-byte inodes | Single-leaf root and Linux two-level tree, AG 18 of 0–18 | 2 |
| Linux V4, 20 TiB, ftype on, 512-byte inodes | Same layouts, AG 31 of 0–31 | 2 |
| Independent clones of these four inputs | Interrupt the first create after COMMIT, recover under Linux | 4 |
| Native V5, both capacities | Format with newfs_xfs, mount RW, perform file tests | 2 |
| Linux V5, both capacities | 256 GiB AGs, rmapbt=1, reflink=1, ordinary unshared files | 2 |
| V4, 400 MiB, four AGs | Write 105 MiB, truncate to zero, rewrite across AG 0 and AG 1 | 1 |

All inputs use 4 KiB blocks, 512-byte sectors and internal logs.
The V5 suite checks creation, multi-AG allocation, overwrites across EOF,
append, shrinking, zero-filled growth, fsync and sparse I/O above 16 TiB.
The offline map checker compares 55 payloads in 55 different AGs on each
V5 image, including AG 72 or 79. The V4 span checker reads every byte.

### V4 growth and readback

Linux prepared the last AG with zero free inodes. The first input held
16,320 inodes in 255 records. The second held 24,512 inodes with a full
right leaf below a Linux-created root. Each normal test added 130 files
with 7-, 100- and 255-byte names. These creations forced three new chunks.
The resulting directories contained 16,449 or 24,641 regular files,
including the original file. Each clean clone had 62 free inodes in its
last AG. The final leaf sizes were 128 and 130 records after promotion,
or 128, 128 and 130 records after splitting the Linux tree.

FreeBSD wrote tags and tested sparse extension, truncation, overwrite and
append at logical byte 17,592,186,073,119. After a read-only remount it
checked the new names and data. A separate Linux guest reopened these
files and checked every original seed name and size with read-only drives.
The eight ordinary large V4 clones cover 1,040 new files. The directory
and inode counts refer to separate copies of the same prepared inputs.

verify.py reads the final AGI and INOBT directly, validates the parent
keys, sibling chains, free masks and counts, then cross-checks the inode
numbers returned by xfs_db. It maps the HIGHEND marker using the actual
AG width and reads the physical bytes directly. The decimal fixture has
268,435,455 blocks per AG and a short last AG. Using an encoded XFS block
number as a linear offset would produce a different address.

### Evidence and recovery scope

- maps.txt and extra-maps.txt contain physical offsets and tree layouts.
- The normal, check, extra and extracheck logs cover ordinary mounts.
  Linux used ro,norecovery on read-only virtual drives.
- The fault and replay logs cover eight independent stopcommit cases.
  The expected EIO is paired with a durable COMMIT marker. Linux replayed
  the journal, checked the created name and selected pre-existing names,
  then unmounted. This tests one injection point, not arbitrary power loss.
- status.txt and the 26 individual .repair reports record Debian 13
  xfs_repair -n -m 3200 -f checks. The 18 ordinary images and eight
  recovered images all returned zero. Warnings about regular-file host
  geometry remain in the reports. No modifying repair was run.
- Run `python3 tests/inobt/audit.py` to audit the saved transcripts.

### Three-level simulation

Run `bash tests/inobt/unit.sh` under Debian 13. The C test includes the
module's actual v4inobt.inc with an in-memory block store and simulated
allocator. It fills a 510-child internal root and all 255 records in
each leaf. Four insert positions exercise low-key changes, middle and
right splits, a new level and free-record lookup. The checker validates
130,051 records per case. It also checks malformed counts, pointers,
keys and duplicate records. The run used AddressSanitizer and UBSan.
Leak detection was disabled because LeakSanitizer could not attach in
the traced environment. See split.txt. No three-level tree was mounted.
The dev11 extension also models 78,128,768 initialized inode slots and
checks the advisory lookup and stale-hint fallback; see the
[production V4 profile](../production-v4/README.md) and its unit results.

## Reproduction

Use an isolated Debian 13 build host with QEMU amd64, genisoimage, Python
3, a static C toolchain, BusyBox static and V4-capable xfsprogs. Set TMPDIR
to a private workspace with SEEK_DATA and SEEK_HOLE, support for sparse
files above 20 TiB and space for multiple clones and boot images. Use
absolute paths. Test only with known inputs and matching kernels.

1. Prepare BSD14 and BSD15 as clean extracted amd64 FreeBSD roots with
   boot/cdboot, the loader, boot/kernel/kernel, base utilities, rescue,
   libraries and default account files. Exclude unused debug files.
2. Follow the cross-build instructions in ../legacy/README.md with the
   matching KERNEL_SRC, SYSROOT and VNODE_HEADERS. Run the cross-build
   script for 14.5 and 15.2 with normal and fault as the second argument.
   Export BUILD14 and BUILD15 as the normal output directories and FAULT14
   and FAULT15 as the injection-enabled directories.
3. Export LINUX_KERNEL, LINUX_MODULES and BUSYBOX for the Debian cloud
   kernel image, its matching modules/kernel directory and static BusyBox.
4. From the project root run `bash tests/inobt/run.sh`. The launcher takes
   no disk argument. It creates private sparse images and runs both guest
   sets on independent copies. The printed temporary directory retains
   all reports and test images. The supplied serial logs omit the FreeBSD
   bootloader screen. Shell transcripts and the separate unit test are
   independent of the stored disk images.

## Remaining limits

V4 requires an explicit rw,v4write mount, root access, trusted metadata,
a clean internal v2 log, v2 inodes, supported flags and no active quotas.
The V4 BNOBT and CNTBT block allocators still require single-level trees.
The INOBT code has a five-level guard and a transaction limit of 24
metadata buffers. One and two levels were exercised on mounted images.
Multi-record V4 recovery at the enlarged buffer limit remains unqualified.
Linux is required for V4 recovery. DIR2 node height, XD2F and deep BMAP
restrictions from the earlier suites still apply. The test did not cover
shared-extent writes, arbitrary Linux mkfs defaults, million-entry
directories, concurrent writers, sustained load or full disks.
