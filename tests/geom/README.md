# Native GEOM xfs_repair validation (alpha.0.2-dev7)

**Experimental software. Disposable virtual devices and offline images
only.** The same upstream 6.13.0 repair algorithms are used for GEOM and
regular files. No Linux compatibility ABI, FUSE, real disks, benchmarks
or production data were used. The dev6 kernel and newfs binaries are
byte-for-byte unchanged.

## Environment and summary

Both FreeBSD 14.5 and FreeBSD 15.2 GENERIC amd64 kernels ran in QEMU TCG.
Each guest used the independently built native static ELF executable for
its FreeBSD release. The upstream patch was reapplied to pristine sources
and the result compared to the compiled sources. Both builds compiled
122 translation units without errors. The host-side offline verifier
used Debian 13 xfsprogs 6.13.0. Binary hashes for this snapshot are in
binaries.sha256; earlier test directories retain their historical hashes.

| Test (per FreeBSD release) | 14.5 | 15.2 |
|---|---|---|
| Clean V4 20 TB / 20 TiB, read-only GEOM | Pass / Pass | Pass / Pass |
| Clean V5 20 TB / 20 TiB, read-only GEOM | Pass / Pass | Pass / Pass |
| V4 512 MiB raw provider, check and repair | Pass | Pass |
| V5 512 MiB GPT partition, check and repair | Pass | Pass |
| V5 512 MiB 4Kn raw provider, check and repair | Pass | Pass |
| V5 GPT label, check | Pass | Pass |
| V5 vnode-backed md(4), check and repair | Pass | Pass |
| V4 regular-file regression, check and repair | Pass | Pass |
| Last AG corruption repair, V4 20 TB / 20 TiB | Pass / Pass | Pass / Pass |
| Last AG corruption repair, native-created V5 20 TB / 20 TiB | Pass / Pass | Pass / Pass |
| Last AG corruption repair, Linux-created V5 rmapbt+reflink 20 TB / 20 TiB | Pass / Pass | Pass / Pass |
| Refuse unsafe device accesses (see below) | Pass | Pass |
| Debian independent offline validation of all repaired images | Pass | Pass |

A Pass refers to the tested fixture, not every possible corruption case.

## Large virtual volumes and physical offsets

The large V4 fixtures were the Linux-created, previously exercised dev6
free-space trees, with 1,050 files each in the final AG, 4 KiB blocks,
512-byte sectors, and 256-byte (20 TB) or 512-byte (20 TiB) inodes.
Native-created V5 fixtures and separate Linux-created V5 fixtures with
rmapbt and reflink were previously exercised by the dev6 kernel; each
contains 55 test files across 55 AGs. See ../freespace/README.md.

First, the four clean V4 and native-created V5 images were presented as
read-only QEMU drives. All four passed no-modify on both kernels.
Next, fresh sparse copies were created for each kernel and fixture. The
AGF version in the **last allocation group** was zeroed (V5 CRC also
becomes invalid). Debian independently detected the fault (exit 1).
The guest then detected it (exit 1), repaired via the raw GEOM provider,
and rechecked with exit 0. The final images were detached by shutting
down QEMU and independently checked by Debian xfs_repair -n -f (exit 0).

| Filesystem | Exact size in bytes | Last AG | Physical injected field byte |
|---|---:|---:|---:|
| V4 20 TB | 20000000000000 | 18 | 19791209226756 |
| V4 20 TiB | 21990232555520 | 31 | 21303037788676 |
| V5 20 TB (both origins) | 20000000000000 | 72 | 19791209300484 |
| V5 20 TiB (both origins) | 21990232555520 | 79 | 21715354649092 |

All twelve large write-repair tests passed. Every corruption location
lies beyond 16 TiB (17592186044416 bytes). Independent post-repair
physical.py checks retained two V4 payloads (including the sparse-file
tail at logical offset above 16 TiB) and confirmed their physical
locations in the final AG. mapcheck.py verified 55 file payloads per V5
fixture, in 55 distinct AGs including the last AG and physical offsets
above 16 TiB. These are targeted payload checks, not a byte-for-byte
comparison of the entire 20 TB/TiB volumes.

## Small device fixtures and safety checks

The small Linux-created V4 and V5 AGF faults were injected in AG 1, the
same procedure as in dev6. The 4Kn fixture was a separate Linux-created
V5 image, with both its filesystem and virtual device sectors set to
4096 bytes. The GPT image contains a fresh Linux filesystem partition
starting at 1 MiB, named xfsgeom. For each of the three faulty raw-device
fixtures, the entire 512 MiB XFS provider was hashed before and after
native -n; every hash matched. No-opt-in write attempts returned 2.
Native write repair returned 0 and a subsequent -n returned 0.
The detached raw, GPT extracted partition, 4Kn and clean RW mount-control
images all passed Debian xfs_repair -n -f (eight small offline checks).

The following cases were rejected on both releases:

- The GPT parent disk rather than its XFS partition (read and write).
- Non-disk character device /dev/null, and -f on a device.
- -d and -L overrides.
- Another open reader or writer, including a write attempt while busy.
- RO mount via GPT alias and RW mount, for both check and repair.
- A 512-byte-sector filesystem attached as a 4Kn provider.
- RW repair of a read-only QEMU provider.

After releasing the reader, or unmounting XFS, the check succeeds.
A valid GPT label and a read-only correctly configured provider were
accepted. A V5 AGF fault on a vnode-backed md device was repaired and
checked, then md was detached and the underlying regular file checked.
A V4 image was also repaired via the previous regular-file backend.
For these two cases, every 4 KiB block was compared after -n (no
changes). The test emitted only repaired blocks, 28 for V5 and 16 for
V4. The verify.py script in ../repair reconstructs these exact changes
on separate Debian copies of the original bad images, and the offline
checks passed on both releases. The compressed block records are
included; the original large images are not distributed.

## Reproducing in a disposable lab

The guest scripts in this directory require a bootable FreeBSD amd64
test ISO with a marker /XFS_DISPOSABLE_GUEST, /test run from its rc script,
the matching xfs_repair and (for mount tests only) xfs.ko, a writable
/mnt, rescue binaries, /usr/bin/env and /sbin/sha256. Use QEMU virtual
raw files only, with no passthrough. For the md test include /restore,
/changed (build from ../repair/*.c), and the sparse dev6-style V4/V5
fault streams under /fixtures/. Their formats and reconstruction code
are in ../repair. Use a separate guest for each group of tests.

The lab/ directory records the executed host launch and clone scripts.
These are lab-specific Bash recipes: set D to the FreeBSD sysroot parent,
T to the dev6 test scratch root, use geom7-dir containing the scratch
path, and a working directory containing alpha (this source tree),
matching native builds in repair-port/ and its build15/ subdirectory,
and the bootable dev6 ISO-root templates. They reference historical
scratch fixture names; reproduce these with the scripts in
../freespace, ../large and ../repair first. Invoke with the appropriate
version argument. Do not execute against host physical devices.

- Create the small 512 MiB images as new regular files using Debian
  mkfs.xfs, with V4 crc=0 and ftype=0, V5 crc=1,rmapbt=1,reflink=1,
  and a separate V5 image with -s size=4096. See the included mkfs
  transcripts and ../repair for the precise feature/size values.
  Copy each image to a new disposable file, then use corrupt-agf.py
  (no --last-ag for AG 1). gpt_fixture.py wraps the corrupted V5
  ordinary file in a new GPT disk image. Copies in each scratch release
  directory are named v4, gpt, clean (uncorrupted V5), four.
- Start run-geom-small for each release. Ensure disk order matches its
  guest script. Perform offline checks on the v4, extracted GPT, four
  and clean fixtures after shutdown. The GPT test partition can be
  extracted by copying the 512 MiB starting at byte 1048576 to a NEW
  regular sparse image, not to any device.
- run-geom-large uses the four clean prior images (attached read-only).
  prepare-large-geom makes separate corrupted clones and checks each
  with Debian; run-geom-large-repair performs the eight repairs.
  run-geom-linux-v5 repeats the process on four Linux-created V5 clones.
- After small tests, create wrong-sector as a fresh copy of the clean
  repaired V4 fixture, and run-geom-md. Validate the reconstructed
  changed blocks using ../repair/verify.py.

Results: results/<release>/ contains the raw serial logs (md block
records separated into gzip), injection offsets, before/after Debian
reports, physical data checks and compiler reports. Each status file
records exit conditions. The large clean checks are in
<release>-large-check.txt. patch-check.txt records source patch verification.

## Remaining limits

The tool is offline only. A raw write requires an initially valid
primary superblock and an internal log; no external logs, realtime
devices, forced log clearing or dirty-log recovery. Regular file mode
uses advisory locking. GEOM access counts and topology checks do not
provide kernel-enforced exclusive access: races remain possible, and
an abort after writes may leave a partially repaired disk. Administrative
isolation is mandatory. Physical media, stacked GEOM classes (e.g. GELI,
mirror, RAID and multipath), other architectures, arbitrarily damaged
superblocks, simultaneous opens during a repair and a broader corruption
matrix are unqualified. The port is not a full implementation of Linux
XFS functionality and does not change the driver's remaining limitations.
