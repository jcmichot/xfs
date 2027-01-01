# Large V4 DIR2 creation and V5 regression tests

**Experimental kernel code. Use disposable files in isolated guests only.**
No original disk, partition, physical device, production server or live data
belongs in this test. Never run the guest scripts on a host. Do not create
the guest marker on a host.

## Evidence for alpha.0.2-dev4

Both amd64 GENERIC kernels ran under QEMU TCG with raw sparse image files,
no network and a private read-only boot ISO. Modules and utilities were
cross-built on Debian 13 with Clang 19 and LLD against matching FreeBSD
headers and sysroots. The bundled binaries in bin/14.5 and bin/15.2 match
the normal builds loaded for the tests. The fault builds are separate and
are excluded from the distribution. No benchmark was run.

Each row ran on **both** FreeBSD 14.5-RELEASE and 15.2-RELEASE.

| Input per release | Exercise | Independent validation |
|---|---|---|
| Linux V4, 20 TB, 256-byte inodes, ftype off | Last AG 18 of 0–18, short final AG | Raw HIGHEND at byte 19,791,214,018,591 |
| Linux V4, 20 TiB, 512-byte inodes, ftype on | Last AG 31 of 0–31 | Raw HIGHEND at byte 21,303,042,859,039 |
| Linux V4, 400 MiB, 4 AGs | Write 105 MiB, truncate to zero, rewrite with new contents | All 105 MiB verified across AG 0 and AG 1 |
| Native newfs_xfs V5, 20 TB and 20 TiB | Format, mount RW, exercise files | 55 distinct AGs on each image including the last |
| Linux mkfs.xfs V5, 20 TB and 20 TiB | Mount RW, exercise files and remount RO | 55 distinct AGs on each image including the last |
| Four interrupted V4 transactions | Stop after durable COMMIT before home metadata writes | Linux replay and offline check on each clone |

The Linux V5 fixtures use rmapbt=1, reflink=0, 256 GiB AGs and 64 MiB
internal logs. All large fixtures use 4 KiB blocks and 512-byte sectors.
The two capacities are 20,000,000,000,000 and 21,990,232,555,520 bytes.
These are sparse backing files. The tests do not fill those capacities.

### Directory and file operations

On each of four large V4 clones, dir2.c created 1,050 files under the
last AG's directory and another 28, 32 and 64 in Linux-created block,
Leaf1 and node directories. Names are 7, 100 or 255 bytes. The last AG
directory grew from shortform to block, Leaf1 and a level-one node with
four linked LeafN pages, an XD2F summary and a BMAP data fork. The last
AG ended with 1,088 inodes, including 36 free. A Linux-created file in
each test directory retained its contents. Deleted Linux names remained
absent. FreeBSD remounted both images read-only. Linux independently
reopened every new name, checked tags, counted entries and verified the
sparse markers. This covers 4,696 newly created files on these four images.

The last new file in each directory received data at logical byte
17,592,186,073,119. The test shrank and re-extended the file, rewrote
two bytes, called fsync, appended through O_APPEND and checked the gap
and HIGHEND. physical.py uses xfs_db AG coordinates and raw file reads
to distinguish logical offsets from physical placement. See maps.txt.
The Linux V4 20 TB image has 268,435,455 blocks per AG. Multiplying by
the actual AG size matters because encoded block numbers skip padding.

The V5 exercise in ../large/exercise.c writes over 2 MiB, checks data,
overwrites across EOF, appends, truncates, checks zero fill, writes beyond
16 TiB and creates 55 more files. Linux readback checks size and marker.
The offline map checks compare all 55 payloads and locate the last AG.
See maps.txt for the two native runs in native.sh and the individual
.map reports for the six V5 runs and two V4 span runs in extra.sh.

### Failure injection and validation

The fault tests use fresh clones and the stopcommit option. The expected
EIO is checked against the kernel COMMIT marker. Linux 6.12.117+deb13-cloud-amd64
replayed each of the eight logs, checked the expected names and unmounted.
The transitions were shortform to block, allocation of a new inode chunk,
and Leaf1 to node on each capacity. The last case starts with 508 entries
and needs another data block as well. See replay-maps.txt. These tests
do not establish general recovery from partial writes or power loss.

Debian 13 with xfsprogs 6.13.0 ran xfs_repair -n -m 3200 -f on 14 clean
images and 8 images after Linux recovery. All 22 returned zero. The
regular-file host geometry warnings remain in the transcripts. No repair
was performed. The Linux readback of ordinary images used read-only
QEMU drives and ro,norecovery. See status.txt, *.repair and the guest logs.
Run `python3 tests/dir2/audit.py` from the source root to check the saved
evidence. The audit never starts a VM or opens a disk.

## Current limits

- V4 requires trusted, clean internal log v2 volumes, v2 inodes, root,
  explicit rw,v4write, 4 KiB data and directory blocks, 512-byte sectors,
  256- or 512-byte inodes and no active quotas. The regular file path
  requires a single link, no active attribute fork and supported flags.
- V4 inode and space allocation still needs single-level INOBT, BNOBT
  and CNTBT roots with suitable space. Growing an inode chunk requires
  a sufficiently large contiguous run. The allocator may skip an AG.
- V4 directory updates support contiguous logical data and index ranges,
  one XD2F page, one internal directory level and a bounded data fork.
  There is no general deep DIR2 split or V4 unlink/rename implementation.
  Large file BMAP restrictions in ../fragmented/README.md still apply.
  Transactions hold at most 15 metadata buffers. A large request can
  have a committed prefix before an error.
- Recovery here relies on Linux. No general V4 recovery by FreeBSD is
  implied. The V5 feature matrix in the top-level README still applies.
  Passing these profiles does not qualify arbitrary Linux volumes,
  million-entry directories, concurrent workloads or production use.

## Reproduction on a Debian 13 build host

Use a private sparse-capable workspace supporting files above 20 TiB,
SEEK_DATA and SEEK_HOLE. Allow space for several guests, boot images and
copies. Install QEMU amd64, genisoimage, Python 3, xfsprogs with V4 mkfs
support, a static C toolchain and a static BusyBox. All environment paths
below must be absolute. Set TMPDIR to the private workspace.

1. Prepare BSD14 and BSD15 as clean extracted amd64 FreeBSD sysroots with
   the matching GENERIC kernel at boot/kernel/kernel, boot/cdboot, loader,
   rescue, libraries, base binaries and default account files. Use the
   minimal kernel tree, excluding unused debug files and modules. Never
   point these variables at a running system or personal configuration.
2. Follow ../legacy/cross-build.sh with KERNEL_SRC, SYSROOT and
   VNODE_HEADERS for each release. Set BUILD14 and BUILD15 to the printed
   normal output directories. Repeat with the fault argument to obtain
   FAULT14 and FAULT15. Alternatively use ../legacy/build-guest.sh inside
   matching disposable FreeBSD build guests.
3. Set LINUX_KERNEL to the Debian kernel image, LINUX_MODULES to its
   matching modules/kernel directory and BUSYBOX to the static binary.
   The initramfs builder uses the Debian cloud kernel module layout.
4. From the source root run `bash tests/dir2/run.sh`. It accepts no disk
   arguments. The driver creates a new private directory and retains the
   sparse copies and reports for inspection. Keep the tests offline.
   QEMU names vtbd0 through vtbd3 and vda through vdd refer exclusively to
   the files generated for the corresponding guest.

The supplied transcripts came from separate host invocations of the
guest scripts. The consolidated launcher uses the same scripts, with
sequential execution and fresh filenames. Its Linux input preparation was smoke-tested. The full launcher has not been run end to end.
Earlier test directories are historical and describe their original builds.
