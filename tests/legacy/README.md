# Large XFS V4 and V5 image tests

Private alpha.0.2-dev2. Use isolated VMs and disposable regular-file images.
The normal FreeBSD test **formats its third drive**. Only use the guest scripts
in purpose-built guests with an empty /XFS_DISPOSABLE_GUEST marker file.
Do not place that marker on any host. Do not pass through a disk.

## Results

FreeBSD 14.5-RELEASE and 15.2-RELEASE GENERIC amd64 ran the native kernel
module and utilities under QEMU TCG. Binaries were cross-built with Clang 19
and LLD against the respective kernel trees and FreeBSD userland sysroots.
The optional native build recipe is included for convenience and was not
used for these builds. Linux used Debian 13, kernel 6.12.117+deb13-cloud-amd64,
and the offline host used Debian 13 xfsprogs 6.13.0.

| Images per FreeBSD version | Test | Result |
|---|---|---|
| dec, V4, 20 TB, 256-byte inodes, ftype=0 | 19 AGs, short AG 18, last AG marker at physical byte 19791209287711 | Pass |
| bin, V4, 20 TiB, 512-byte inodes, ftype=1 | 32 AGs, last AG marker at physical byte 21303037861919 | Pass |
| span, V4, 400 MiB | One 105 MiB file spans AGs 0 and 1, truncate to zero, rewrite and verify | Pass |
| v5, newfs_xfs | 20 TB on 14.5 and 20 TiB on 15.2, 55 distinct AGs including the last | Pass |
| ld and lb, V5, Linux mkfs.xfs | 20 TB and 20 TiB on each OS, 73 and 80 AGs, respectively | Pass |
| dec and bin fault clones | Interrupt after COMMIT, recover file creation and sparse allocation using Linux | Pass |

All 16 offline checks returned zero with xfs_repair -n. This includes four
checks after Linux replay. The regular-file host geometry warnings appear
in the transcripts. No repair was requested. The no-recovery warnings on
Linux read-only mounts are expected with norecovery. The first rejected
mount in each V4 test checks the explicit write gate. The EIO messages in
fault runs correspond to the injected failure. See the matching .txt, .map,
.mkfs and .repair files. The earlier tests/large directory contains dev1
results, including read-only V4 tests. The original images are excluded.

The normal V4 test overwrites existing Linux data in AG 1 and the last AG.
In both directories it creates files, writes 2097205 bytes, checks an
overwrite crossing EOF, appends, shrinks, extends, checks zero fill, writes
at offset 17592186048543, fills holes out of order, truncates and reuses
blocks. The V5 exercise performs the primary file operations and creates
55 more files. Linux reopens the ten large clean outputs read-only.
The offset in a sparse file and the physical device address are independent.
The span case separately checks physical multi-AG allocation for one file.

## Reproduction

1. On a Debian test host with tmpfs or another sparse-capable filesystem
   supporting files over 20 TiB, run `sh tests/legacy/fixtures.sh`. Keep the
   printed directory private. Check available memory and storage first.
   Linux must have V4 support. Use an isolated guest with a RAM or CD root,
   no network and only the stated raw virtio-blk files, in the stated order.
2. Attach dec and bin to Debian, run ../large/populate.sh with sh -e, check both
   READY markers and power down. In the fixture directory run clone.py using
   Python 3. Use a fresh directory for each run. Placement depends on Linux
   allocation decisions. Verify /d18/data and /d31/data refer to the last
   AG using xfs_db before running tests.
3. For each release V, use the matching normal xfs.ko, newfs_xfs, exercise,
   legacy and span at the FreeBSD guest root. See build-guest.sh. Attach
   decV, binV, v5V, spanV in this order. Run native.sh and require DONE.
   In another boot attach ldV and lbV only, run linux5.sh and require
   DONE_LINUX5. Shut down before host inspection.
4. For every offline output run `xfs_repair -n -m 3200 -f IMAGE`. Require
   zero status. Run `python3 mapcheck.py IMAGE` on each large clean image,
   and spancheck.py on each span image, with assertions enabled.
   For Linux verification attach decV, binV, v5V for 14.5 followed by the
   same three for 15.2, all host read-only. Run linux-check.sh. For each
   ldV, lbV pair use ../large/linux-check.sh in a separate guest.
5. For each V attach only dec-fault-V to Debian and run empty.sh. Power down.
   Verify the empty /d18 shortform directory has i8count zero. Boot FreeBSD
   with the fault build and the two corresponding fault images in dec, bin
   order. Run fault.sh. Require two durable COMMIT messages and DONE_FAULT.
   Power down. Boot Debian with those same writable fault copies and run
   replay.sh. Require both REPLAY markers. After shutdown repeat step 4's
   offline xfs_repair checks on these images. The fault module is excluded
   from the regular binaries.

## Scope

All images have 4 KiB filesystem and directory blocks and 512-byte sectors.
The V5 Linux profiles use rmapbt=1, reflink=0, 256 GiB AGs and a 64 MiB
internal log. Default Linux mkfs profiles can differ. The V4 path requires a
clean v2 internal log, v2 inodes, no active quotas and an explicit v4write
mount option. It assumes structurally valid trusted images. It supports
root-only writes to single-link ordinary files with initialized inline extent
records, no active attributes and no special flags. Creation requires space
in a local DIR2 fork and a free inode in an existing chunk. The allocator
uses single-level BNO/CNT and INOBT trees. Transactions stage at most 12
metadata buffers. Unsupported operations can fail after earlier chunks
of a large request have committed. No V4 directory growth, BMAP mutation,
unlink, rename, general log recovery or Linux feature parity is claimed.
A clean check does not prove crash safety or preservation of unrelated data.

## Cross-build

Run from the root of this distribution on Debian 13. Set KERNEL_SRC to
the absolute path of the matching FreeBSD sys source directory, SYSROOT to
the extracted amd64 FreeBSD userland, and VNODE_HEADERS to the directory
containing the generated vnode_if*.h for that kernel. Run
`bash tests/legacy/cross-build.sh 14.5` or substitute 15.2. The output
directory is printed. Add a second argument `fault` only for step 5.
