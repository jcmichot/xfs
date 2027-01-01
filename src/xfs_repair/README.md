# Native xfs_repair for FreeBSD (experimental)

The program is the upstream xfsprogs 6.13.0 repair engine, not a wrapper
around Linux, not a rewrite, and not a kernel module. It runs as a native
amd64 FreeBSD ELF executable. The algorithms, phases and disk format are
from upstream; the patch adapts the platform, regular image I/O and native GEOM device I/O.

The bundled, unmodified upstream source archives and the local patch
constitute the corresponding source for the separate executable.
The xfsprogs repair engine is GPL-2.0; consult its included LICENSES and
per-file SPDX identifiers. liburcu 0.15.2 is linked statically; its
upstream license files (LGPL and other notices) are in its archive.
These licenses apply to this separate user-space program, not to the
independently distributed BSD-2-Clause kernel module.

| Source archive | Origin | SHA256 |
|---|---|---|
| xfsprogs_6.13.0.orig.tar.xz | https://deb.debian.org/debian/pool/main/x/xfsprogs/ | 0459933f93d94c82bc2789e7bd63742273d9d74207cdae67dc3032038da08337 |
| liburcu-0.15.2.tar.bz2 | https://deb.debian.org/debian/pool/main/libu/liburcu/liburcu_0.15.2.orig.tar.bz2 | 59f36f2b8bda1b7620a7eced2634f26c549444818a8313025a3bb09c0766a61d |

## Build

On FreeBSD amd64, with clang, gmake and python3 installed:

    cd src/xfs_repair
    sh build.sh

The native build recipe uses the included archives; it does not fetch Linux
binaries or require a Linux compatibility layer. The complete validation archive includes binaries that
were cross-compiled with Clang 19 and LLD against the corresponding
FreeBSD 14.5 and 15.2 sysroots and executed on those GENERIC kernels.
The patch application was verified on fresh upstream sources. Building
this script directly on a separately installed FreeBSD host is untested.
The Git repository distributes the corresponding sources and build recipe;
its source checkout does not contain the prebuilt repair executables.

## Use

Only offline, disposable virtual disks and regular images. No real disks.
The standalone repair tool does not require the XFS kernel module.

For a detached regular file:

    xfs_repair -n -f image.xfs
    env XFS_REPAIR_EXPERIMENTAL_IMAGE=1 xfs_repair -f image-copy.xfs

Regular-image mode uses an advisory flock, which is not proof that the
image is detached from all providers. The operator must ensure that.

For a verified disposable provider in an isolated FreeBSD guest:

    xfs_repair -n /dev/vtbd0
    env XFS_REPAIR_EXPERIMENTAL_GEOM=1 xfs_repair /dev/vtbd0

The GEOM mode uses the native device descriptor and libgeom, not a Linux
block device ABI. It resolves devfs aliases, identifies the provider
with DIOCGPROVIDERNAME, obtains 64-bit size with DIOCGMEDIASIZE and
logical sector size with DIOCGSECTORSIZE. It probes read-only first,
checks that there is exactly one active DEV consumer (its own), checks
ancestor consumers and the mount table, and rejects parent disks with
visible partitions. It rechecks geometry and access before physical
writes, and requires DIOCGFLUSH for writes and final device flush.

**This is NOT a kernel-enforced exclusive reservation.** FreeBSD's
GEOM DEV open implementation does not grant exclusive access through
O_EXCL on the tested releases. A competing opener or topology change
can occur between a check and a write. Keep providers offline and
administratively isolated until the repair process has exited. The
checks are additional fail-closed precautions, not a production safety
guarantee. A failure after some writes can leave a partly repaired disk.

The initial write path requires a valid primary superblock with matching
geometry, an internal log and no realtime section. No-modify on 4Kn
also requires a valid primary superblock. The actual filesystem sector
size must be at least the provider logical sector size, and the declared
filesystem must fit within the device. Raw I/O is aligned to the logical
sector. A 512-byte-sector filesystem on a 4Kn provider is refused.

Tested: V4 and V5 on virtual disks, V5 GPT partitions and labels, V5
4Kn and vnode-backed md(4). The engine also repaired final-AG AGF
corruption on V4 and V5 at both 20 TB and 20 TiB. Layered configurations
such as GELI, multipath, GEOM mirror/RAID, SAN and physical devices
have not been qualified. There is no new kernel write-path change.

The dangerous -d and forced log clearing -L options are deliberately
disabled. Dirty logs must be recovered under Linux on a separate copy.
Prefetch is disabled because its threaded path stalled in the lab.
The checker and write repair were tested on the documented cases only;
this is not equivalent to Linux xfs_repair for every feature/layout.
See tests/geom for current evidence and tests/repair for the preceding
build. Do not use on production storage.
