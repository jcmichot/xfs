# Large volume regression tests

Use isolated QEMU guests with disposable regular file images only.
Never attach a real storage provider. The FreeBSD guest **formats vtbd2**.
The supplied guest scripts require an empty /XFS_DISPOSABLE_GUEST marker
in the test initramfs or ISO. This distribution guard was added after the runs.
Do not place that marker on any host.

## Reproduction

1. On a sparse-capable filesystem (tmpfs in the original runs), use
   `sh fixtures.sh` with Debian 13 xfsprogs 6.13.0. It creates a private
   directory containing two sets of four images. The images are excluded
   from the distribution. Run the following steps separately for each set.
2. In a Debian 13 guest with Linux 6.12.117+deb13-cloud-amd64 and BusyBox,
   attach dec and bin as vda and vdb. Load XFS and virtio_blk. Run
   populate.sh once per set, then shut the guest down. Confirm both READY
   markers. Use a shell with set -e and mounted proc, sysfs and devtmpfs.
3. Build the module and formatter using the instructions in the main README.
   Compile exercise.c with `cc -O2 -Wall -Werror -o exercise exercise.c`.
   Put xfs.ko, newfs_xfs, exercise and the marker at the guest root.
   In each FreeBSD guest attach dec and bin as **read-only** virtio-blk
   images vtbd0 and vtbd1. Attach its own fresh v5 image as vtbd2. Run
   native.sh and check for DONE. Shut down the guest before inspecting files.
4. Run `xfs_repair -n -m 3200 -f IMAGE` on each offline regular file,
   including the V4 inputs. Require exit status zero. The test host's
   regular-file geometry warnings are included in the transcripts.
   Run `python3 mapcheck.py IMAGE` with Python assertions enabled.
   It verifies bytes at the physical AG locations decoded from xfs_db.
5. Attach v514.5 and v515.2 read-only as vda and vdb in a separate Linux
   guest. Run linux-check.sh with set -e. Check both VERIFIED markers.
   The Linux no-recovery warning is expected with ro,norecovery.
   The separate host20.repair file covers a 20 TiB empty image made by
   the same formatter compiled under Debian.

## Coverage and limits

Both FreeBSD versions used amd64 RELEASE kernels under QEMU TCG.
Modules and guest utilities were cross-built with Debian Clang 19 against
the respective kernel sources and userland sysroots. Native execution
in FreeBSD guests was tested. Native compilation was not repeated.

The first set uses 256-byte V4 inodes and the default AG count.
The 20 TB volume has 19 AGs. The 20 TiB image has 20 AGs and mkfs.xfs
leaves 20 blocks unused. The second set uses 512-byte V4 inodes and
32 AGs, including an exact 20 TiB filesystem. Both sets use ftype=0
on dec and ftype=1 on bin. All filesystems use 4096-byte blocks and
512-byte sectors. Each guest reads 48 independently placed file payloads,
enumerates a directory with 800 entries, checks a symbolic link and reads
the last extent of a fragmented sparse BMAP file. V4 is read-only.

The first V5 outputs are 20 TiB with 80 AGs. The second are 20 TB with
73 AGs and a short final group. Each guest creates a file, writes and checks
2097205 bytes, overwrites across EOF, appends, shrinks, re-extends, checks
zero fill and writes four bytes at offset 17592186048543. It also creates
55 files distributed over 55 AGs. Offline checks cover all 55 payloads,
including the last AG. Linux checks file sizes and the high-offset marker.

These tests do not fill the images. Multi-AG placement of distinct files
does not demonstrate arbitrary cross-AG extension of one file. No claim of
general crash safety or compatibility with unknown production images is made.
