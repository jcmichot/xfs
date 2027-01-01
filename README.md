<p align="center">
  <img src="docs/LogoXFS.webp" alt="XFS for FreeBSD" width="600">
</p>

# XFS for FreeBSD — alpha-0.3

> [!CAUTION]
> ## ALPHA SOFTWARE — DO NOT USE IN PRODUCTION
>
> **You may permanently lose every file on a disk. There is NO guarantee against data loss, corruption or an unusable filesystem.**
>
> This experimental kernel module can silently corrupt file contents or metadata, make a volume unreadable by Linux, or crash FreeBSD. A failing mount or recovery operation can still change the disk. Read-only operation is not a guarantee of safety.
>
> **Use isolated virtual machines and disposable disk images only.** Keep original volumes disconnected and independently verified backups offline. Never attach a production disk or the only copy of any data to this software.
>
> The software is provided **AS IS**, without any warranty, including data integrity, recoverability or fitness for a particular purpose. A clean `xfs_repair -n` is necessary for our tests, but does not guarantee that file data survived.

## Project

XFS for FreeBSD is an experimental native C implementation of the Linux XFS
on-disk format for **FreeBSD 14.5 and 15.2 (amd64)**. It uses FreeBSD VFS and
GEOM directly through the kernel module `xfs.ko`. There is no FUSE layer and
no Linux filesystem service.

The objective is to exchange XFS V4 and V5 filesystems with Linux, including
large existing Linux volumes. The project includes:

- Native kernel filesystem driver, with experimental read/write support.
- `newfs_xfs`: a native experimental XFS V5 formatting utility.
- `xfs_repair`: a separately licensed native port of the upstream xfsprogs
  repair engine, for offline checking and selected repairs.
- Disposable-image regression tests and independent metadata audits.

**Linux feature parity is not complete.** The current release advances both
V4 and V5 compatibility; it does not make the entire Linux XFS feature set
safe or available on FreeBSD.

## Compatibility with Linux

The Linux column refers to Debian 13 XFS with the corresponding format and
kernel features enabled. V4 support in Linux is legacy and may depend on the
kernel configuration; V5-only features do not apply to V4.

- **Yes:** implemented for the documented profile.
- **Partial:** implemented only for certain metadata layouts, geometries or
  operation combinations. It does not mean full Linux compatibility.
- **No:** unavailable or outside the supported experimental scope.
- **N/A:** not applicable to that disk format.

No status below is a production safety guarantee.

### Volume and geometry

| Operation / feature | Linux | FreeBSD V4 | FreeBSD V5 |
|---|:---:|:---:|:---:|
| Create a filesystem natively | Yes | No | Partial |
| Mount a clean filesystem read-only | Yes | Partial | Partial |
| Mount a clean filesystem read-write | Yes | Partial (explicit `v4write`) | Partial |
| Unmount a supported volume | Yes | Yes | Yes |
| Partition or vnode-backed disk image | Yes | Yes | Yes |
| Multiple allocation groups | Yes | Partial | Partial |
| Non-power-of-two AG size, short final AG | Yes | Partial | Partial |
| Volumes of 20 TB and 20 TiB, physical addresses beyond 16 TiB | Yes | Partial | Partial |
| Grow mounted filesystem | Yes | No | No |
| Freeze / thaw | Yes | No | No |
| External log or realtime device | Yes | No | No |

### Files, directories and namespace

| Operation / feature | Linux | FreeBSD V4 | FreeBSD V5 |
|---|:---:|:---:|:---:|
| Open, read and close regular files | Yes | Partial | Partial |
| Read sparse or fragmented files | Yes | Partial | Partial |
| Create regular files | Yes | Partial | Partial |
| Overwrite data | Yes | Partial | Partial |
| Append / extend | Yes | Partial | Partial |
| Truncate | Yes | Partial | Partial |
| Write sparse files | Yes | Partial | Partial |
| `fsync` | Yes | Partial | Partial |
| Delete files | Yes | Partial | Partial |
| Unlink / replace last name of an open regular file | Yes | Partial | Partial |
| Continue descriptor access after unlink | Yes | Partial | Partial |
| Rename within a directory | Yes | Partial | Partial |
| Move / replace files between directories | Yes | Partial | Partial |
| Create and remove subdirectories | Yes | Partial | Partial |
| Move / replace directories across parents | Yes | Partial | Partial |
| Read and create symbolic links | Yes | Partial | Partial |
| Create / remove hard links | Yes | Partial | Partial |
| Write through a hard link | Yes | Partial | Partial |
| File tree copy using `rsync -av` | Yes | Partial | Partial |
| Hard-link preservation using `rsync -avH` | Yes | Partial | Partial |
| Interrupted, sparse, incremental and deletion workloads with rsync | Yes | Partial | Partial |
| Long names and directory enumeration | Yes | Partial | Partial |
| Read shortform, block, Leaf1, LeafN and node directories | Yes | Partial | Partial |
| Modify large indexed directories | Yes | Partial | Partial |
| Convert directory formats | Yes | Partial | Partial |
| Merge index leaves across different parents | Yes | Partial | Partial |
| Merge internal DA nodes and reduce root height | Yes | Partial | Partial |
| Reclaim data, index and free-space summary blocks | Yes | Partial | Partial |
| Clone files using reflink | Yes (V5) | N/A | No |
| Online file defragmentation | Yes | No | No |

### Allocation and metadata

| Operation / feature | Linux | FreeBSD V4 | FreeBSD V5 |
|---|:---:|:---:|:---:|
| Read inline extents and BMAP trees | Yes | Partial | Partial |
| Allocate / release blocks | Yes | Partial | Partial |
| Allocate / release inodes, including above 32 bits | Yes | Partial | Partial |
| Update BNOBT / CNTBT free-space trees | Yes | Partial | Partial |
| Update INOBT | Yes | Partial | Partial |
| Update FINOBT | Yes (V5) | N/A | Partial |
| Update RMAPBT | Yes (V5) | N/A | Partial |
| Update REFCNTBT / copy-on-write | Yes (V5) | N/A | Partial |
| Convert inline extents to BMAP | Yes | Partial | Partial |
| Split, merge and redistribute BMAP nodes | Yes | Partial | Partial |
| Truncate deep BMAP files and retire metadata | Yes | Partial | Partial |
| Convert Linux unwritten extents during writes | Yes | Partial | Partial |
| Metadata CRC32C / UUID checks | Yes (V5 CRC) | N/A (CRC) | Partial |
| Bigtime and large extent counters | Yes (V5) | N/A | Partial |
| Ownership, permissions and timestamps | Yes | Partial | Partial |
| Change mode, ownership and timestamps | Yes | Partial | Partial |
| Report inode usage via `statfs` | Yes | Partial | Partial |
| Read / write extended attributes | Yes | Partial | Partial |
| Read POSIX ACLs | Yes | No | Partial |
| Fully enforce Linux ACLs / security labels | Yes | No | No |
| Enforce user, group and project quotas | Yes | No | No |

### Journaling and administration

| Operation / feature | Linux | FreeBSD V4 | FreeBSD V5 |
|---|:---:|:---:|:---:|
| Detect dirty internal log | Yes | Yes | Yes |
| Journal supported metadata changes | Yes | Partial | Partial |
| Linux replays tested FreeBSD transactions | Yes | Partial | Partial |
| Native replay of dirty Linux journal | Yes | No | Partial |
| Transactions spanning log records | Yes | Partial | Partial |
| Native replay of interleaved transactions | Yes | No | Partial |
| Native completion of arbitrary deferred operations | Yes | No | No |
| Native recovery of arbitrary partial home writes | Yes | No | Partial |
| Native replay of buffer cancellations / reflink and quota intents | Yes | No | No |
| Native persistent orphan cleanup after crash | Yes | No | No |
| Offline regular-image checking with `xfs_repair -n` | Yes | Partial | Partial |
| Offline regular-image repair | Yes | Partial | Partial |
| Offline native GEOM provider checking / repair | Yes | Partial | Partial |
| Scrub a mounted filesystem | Yes | No | No |

## What has been exercised

The [current validation report](tests/dev14.12/README.md) distinguishes
the release build from diagnostic builds, current tests from inherited
results, and successful cases from unqualified layouts. No real disks
were used.

- **Large V4 volumes:** Linux-created 20 TB (19 AGs, 256-byte inodes,
  DIR2 without file types) and 20 TiB (32 AGs, 512-byte inodes, DIR2 with
  file types), 4 KiB filesystem blocks and 512-byte sectors. File operations
  reach the last AG and physical offsets above 16 TiB. Earlier tests also
  exercise three-level V4 free-space trees and highly fragmented volumes.
- **V5 native creation and multi-AG operations:** fixed formatter profile
  with native creation, regular files, overwrite, append, truncate, sparse
  files and supported high-inode allocations. Both kernels have tested a
  20 TiB + 32 MiB native image and its short last AG.
- **Directory reclamation:** V4 small Leaf1 directories can now shrink to
  one block and then shortform. V5 has checked cross-parent DA leaf merges,
  including live entries on both sides, internal parent retirement and root
  contraction, and dense LeafN-to-Leaf1 conversion with summary reclamation.
- **Fragmented V5 AGs:** the single-leaf BNOBT/CNTBT editor accepts the full
  505-record capacity of a 4 KiB CRC-enabled leaf, rather than its previous
  artificial 121-record limit. Working records are on the heap, not the
  small kernel stack. Multi-level V5 free-space mutations remain incomplete.
- **Interoperability:** file contents, names, link counts and allocation
  counters are checked after remount. Earlier development includes actual
  rsync 3.4.1 copy, hard-link, incremental, interrupted, sparse and deletion
  workloads. Linux read/write rechecks and Debian 13 offline repair
  transcripts are retained in the full validation archive.

The wide-directory fixtures use synthetic entries; a 280,000-name DA
fixture uses hard links to one empty inode to isolate index mutations.
Earlier V4 testing covered one million long directory names. Neither
fixture is a qualification of production volumes containing comparable
numbers of independent allocated inodes.

### Important remaining restrictions

- V4 writing requires the explicit experimental `v4write` mount option.
  The qualified V4 profiles use clean internal log v2, 256- or 512-byte
  inodes, 4 KiB blocks and 512-byte sectors.
- V5 writing and native formatting support selected geometries and
  feature combinations; the native formatter covers 512 MiB to 32 TiB
  in its fixed profile. It reports an omitted subminimum final AG.
- Arbitrary deep free-space, RMAP, INOBT and FINOBT tree edits, sparse
  inode chunks, shared extents, multi-AG transactions, all attribute
  formats and all directory/BMAP reclaim combinations are not complete.
  Some operations are refused before commit; large operations may complete
  partially through multiple transactions.
- An optional compaction can be skipped if required allocator, mapping, or
  journal preconditions are not met. The V5 last-LeafN conversion currently
  requires a supported dense best-space table and allocation path.
- General native log replay, outstanding deferred intents and persistent
  orphan recovery remain incomplete. Ordinary mounts refuse dirty logs;
  do not clear a journal to force a mount. Recover only a separate copy
  with Linux, then verify all metadata and data.
- A successful synthetic test does not qualify previously unseen
  geometries, full production-scale inode populations or physical media.

## Build and install

Use only an isolated amd64 FreeBSD 14.5 or 15.2 test guest with its matching
kernel sources. All kernel and userland source files live under `src/`.

```sh
cd src
make clean
make
```

The default build creates `xfs.ko` and `newfs_xfs`.

The complete validation archive includes the matching native repair
binaries under `bin/14.5/` and `bin/15.2/`. For a source-only Git checkout,
build the separately licensed repair program first (see
[`src/xfs_repair/README.md`](src/xfs_repair/README.md) for dependencies and
the status of its native build recipe):

```sh
cd xfs_repair
sh build.sh
cd ..
make install XFS_REPAIR_BIN="$PWD/xfs_repair/xfs_repair"
```

Alternatively, from the complete archive, run `make install` in `src/`
as root; the matching bundled repair executable is selected automatically.

| Installed path | Component |
|---|---|
| `/boot/kernel/xfs.ko` | Kernel filesystem driver |
| `/usr/local/sbin/newfs_xfs` | Native experimental V5 formatter |
| `/usr/local/sbin/xfs_repair` | Native experimental offline repair |

The installer checks the matching repair utility before installing.
Override the paths with `KMODDIR` and `XFS_SBINDIR`. For a staging
directory use `DESTDIR=/path/to/staging NO_XREF=yes`. Installation does
not load the module or enable it at boot. Unmount every XFS filesystem
before unloading an older module.

## Disposable-image example

Run in a dedicated VM with no production storage attached. The formatter
creates a new file and refuses to replace an existing regular image.

```sh
kldload /boot/kernel/xfs.ko
newfs_xfs -N -s 1024 -L XFSTEST /tmp/xfs-test.img
newfs_xfs -s 1024 -L XFSTEST /tmp/xfs-test.img
mkdir -p /mnt/xfs-test
md=$(mdconfig -a -t vnode -f /tmp/xfs-test.img)
mount -t xfs -o rw "/dev/$md" /mnt/xfs-test
printf 'disposable test\n' > /mnt/xfs-test/probe
sync
umount /mnt/xfs-test
mdconfig -d -u "${md#md}"
xfs_repair -n -f /tmp/xfs-test.img
```

For a **separate disposable copy** of a clean Linux-created V4 image,
use `-o ro` initially; experimental writes explicitly require
`mount -t xfs -o rw,v4write`. A V5 writable clone uses `-o rw`.
An image created with Linux must be cleanly unmounted first.

Verify the image independently under Linux, including a read/write
remount, file checksums and `xfs_repair -n` after unmount. Do not mount
the same image simultaneously on multiple systems. Never use a real
disk for alpha testing.

## Native repair tool

The native amd64 FreeBSD repair engine is based on upstream xfsprogs
6.13.0. It is not a Linux emulator and does not require the kernel
module. The source archives, FreeBSD patch, build recipe and license
notices are in [`src/xfs_repair/`](src/xfs_repair/README.md).

Only offline, disposable images and selected virtual GEOM providers
have been tested. For a detached regular image:

```sh
xfs_repair -n -f image.xfs
# Destructive repair is deliberately opt-in, on a separate copy only.
env XFS_REPAIR_EXPERIMENTAL_IMAGE=1 xfs_repair -f image-copy.xfs
```

The GEOM backend checks geometry, consumers and mount state and requires
flush support for writing; these checks are not a kernel-enforced
exclusive reservation. Do not use it on live or physical devices.
Forced log clearing and external logs/realtime devices are not supported.
See [the repair documentation](src/xfs_repair/README.md) for constraints.

## Repository layout and tests

- `src/`: kernel C sources, include files, formatter and native repair port.
- `docs/`: project artwork.
- `tools/`: supplementary recovery and test utilities.
- `tests/`: test probes, reproducible guest scripts, metadata auditors and
  validation summaries. Raw transcripts and matching binaries remain in
  the complete release archive; historical test-directory names identify
  the original development fixtures.

See [RELEASE.md](RELEASE.md) for changes, and
[tests/dev14.12/README.md](tests/dev14.12/README.md) for this release's
validation. Include the kernel release, architecture, Git commit,
filesystem geometry and reproduction steps when reporting problems.
Remove private information and never upload original disk images.

The kernel module and independent formatter use the root [BSD-2-Clause
license](LICENSE). The separate xfsprogs repair engine and liburcu retain
their upstream licenses; see the repair source folder for notices and
corresponding sources.

## References

- [FreeBSD Architecture Handbook](https://docs.freebsd.org/en/books/arch-handbook/)
- [Linux XFS documentation](https://docs.kernel.org/filesystems/xfs/index.html)
- [XFS administration tools](https://git.kernel.org/pub/scm/fs/xfs/xfsprogs-dev.git/)
