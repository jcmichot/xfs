# V4 namespace and interoperability — alpha.0.2-dev14.3

**ALPHA. Disposable images in isolated VMs only. No guarantee of data
integrity or recoverability; never use on production storage.**

## Base and changes

Base: saved dev14.2 archive SHA256
`5fd5471cdb247a9abd3ffb4403af25227b8e492be985a45d9aef6f657260ede2`.
The dev14 merge, subsequent V5 links and V4 multi-extent preallocation
fixes are preserved. No on-disk format changes. The formatter and native
FreeBSD xfs_repair source are unchanged. The new namespace paths apply
only to the experimental V4 `rw,v4write` mount profile.

- Create V2 regular inodes, directories and symbolic links in V4 DIR2
  shortform, block, Leaf1 and node parents. Write short symlinks inline;
  use one raw data block (no V5 XSLM header) for longer targets, flushing
  the data before exposing the new name through the journal.
- Hard links to regular files and symbolic links share the original
  inode, including data, size, permissions, ownership and timestamps.
  Non-final unlink updates only the namespace and inode link count.
- Delete DIR2 hash entries in block, Leaf1 and LeafN directories,
  merge the adjacent free byte ranges and maintain the free-space
  summaries. For shortform directories recompute the 32-/64-bit inode
  representation, including the parent field, after removal.
- Support local or cross-parent regular-file and symlink rename,
  including replacement of supported victims; same-parent directory
  rename without replacement. Insertion, deletion, inode link counts,
  INOBT release and eligible data block reclamation share the transaction.
- Allow metadata changes on V4 vnodes (owner, group, supported mode,
  access/modify/change times). V4 timestamps have the signed 32-bit
  seconds limit and no birthtime. No arbitrary xattrs/ACL mutation.
- Final retirement updates the actual INOBT record, AGI and superblock
  free inode counts. It does **not** assume the inode chunk is aligned
  to 64 inode numbers. A real Linux-created V4 image exposed this
  previously untested case: target relative inode 303 lies in the
  INOBT chunk starting at 288, not at `303 & ~63` (256). Before the
  correction the rename failed with EIO and the image passed offline
  repair; after the correction the workload completed. A distinct
  predecessor search and relative bit calculation fix the case.

## Build and environment

Both normal modules and the formatter were strictly cross-compiled for
amd64 using Clang 19, LLD and the matching FreeBSD 14.5 and 15.2 kernel
source, generated vnode headers and userland. They are the modules used
in the QEMU FreeBSD guests (not merely host tests).

The Linux test guest uses Debian 13 kernel 6.12.117+deb13-cloud-amd64.
The Debian 13.7 host was missing mkfs.xfs, xfs_db, xfs_repair and rsync
at the start. The first three programs were rebuilt from the unmodified
upstream xfsprogs 6.13.0 source archive already included in the project,
with bundled liburcu 0.15.2, Debian runtime libuuid/libblkid/libinih, and
local minimal declarations for those libraries' ABI where development
headers were absent. Build flags included time.h and sys/time.h. No
FreeBSD repair patch was applied to the Linux tools. The supplied
`build-debian-tools.sh` records this fallback build procedure. The
package mirror was unavailable; actual rsync was not obtained or run.

There was an initial exploratory hand-built fixture that Linux mounted,
but offline repair rejected its inode alignment. It is not counted as
validation and was discarded. All final normal tests below use genuine
Linux mkfs.xfs and independently populated copies. Files larger than
16 TiB were sparse regular files on tmpfs, not real devices. The
FreeBSD test VMs had only the disposable virtual data disk. The offline
checks were performed detached; no host filesystem mount was used.

## Normal V4 acceptance matrix

Two independently formatted Linux images; each populated by Linux with
five parent layouts and 6,500 existing 180-character names in one
BMAP-backed DA directory, plus a directory in each AG. The large
folder had 312 BMAP extents in each initial image. A separate copy of
each seed was used for each FreeBSD release.

| Geometry | 20 TB production shape | 20 TiB alternate shape |
|---|---:|---:|
| Data blocks, 4 KiB | 4,882,811,520 | 5,368,709,120 |
| Allocation groups | 19 | 32 |
| Nominal AG blocks | 268,435,455 | 167,772,160 |
| Inode size | 256 B | 512 B |
| ftype | 0 | 1 |
| Sector size | 512 B | 512 B |
| Internal log v2 | 64 MiB | 64 MiB |

The 20 TB shape matches the supplied data and AG geometry; it does not
replicate the production 2,038 MiB log, 85–109 million live files, or
production free-space fragmentation. Those earlier geometry/log
experiments are retained as historical evidence, not rerun here.

The same `namespace.c` and `rename.c` workloads were run on each copy:

- All five link workloads from dev14.1, including symlink metadata,
  cross-parent rename and replacement, hard links to symlinks, shared
  regular-file writes/truncate/chmod, non-final unlink with an open
  descriptor, and a multiply linked replacement target.
- Target lengths 156, 157, 412, 413 and 1023 bytes (cover both inode
  sizes' inline/remote boundaries). Test stable inode identity, link
  count, payload and final unlink of each length.
- Last-AG child directory creation, file allocation and shared writes,
  shortform directory rename, empty rmdir and rejection of nonempty
  rmdir. Assert used inode counts and dotdot identity.
- Create 16 subdirectories in the large BMAP-backed directory, write
  child payloads, rename the 16 children, check parent nlink and all
  contents. Run the existing 214 temporary-name renames (including
  replacement and across directory formats) with payload checks.
- Use actual FreeBSD `pax -rw -pe` to copy a mixed source tree with
  nested directories, a relative and dangling symlink, hard links,
  mode and mtime. Confirm these after clean read-only FreeBSD remount.
- Verify all 6,500 original payloads and all persisted additions after
  FreeBSD RO remount, independent Linux RO mount, and Linux RW mount.
  On Linux RW, remove persisted alias pairs and symlinks; verify the
  rest. Offline `xfs_repair -n` on the seed, on every FreeBSD result,
  and after each Linux RW mutation.

| Operation | 20 TB / 14.5 | 20 TB / 15.2 | 20 TiB / 14.5 | 20 TiB / 15.2 |
|---|---|---|---|---|
| Strict build, load and V4 RW mount | PASS | PASS | PASS | PASS |
| Links and metadata in five parent formats | PASS | PASS | PASS | PASS |
| Last AG and high inode; counters | PASS | PASS | PASS | PASS |
| 16 large-parent subdirectories and renames | PASS | PASS | PASS | PASS |
| 214 temporary-file renames | PASS | PASS | PASS | PASS |
| Real pax archive copy | PASS | PASS | PASS | PASS |
| FreeBSD RO remount, original and new contents | PASS | PASS | PASS | PASS |
| Independent Linux RO and RW readback | PASS | PASS | PASS | PASS |
| Debian xfs_repair -n after FreeBSD and Linux RW | PASS | PASS | PASS | PASS |

Physical mapping is calculated from `xfs_db`'s actual AG number and
relative block and the non-power-of-two AG geometry, not from the
encoded startblock. `mapcheck.py` validates physical byte location and
final-AG membership. Independent Linux readback confirms the contents.

### Last-AG physical and inode accounting results

| Profile | Both FreeBSD releases: payload AG | Physical byte address | Used inodes after FreeBSD remount | After Linux RW cleanup |
|---|---:|---:|---:|---:|
| 20 TB | 18 | 19,791,209,275,392 | 7,320 | 7,310 |
| 20 TiB | 31 | 21,303,037,853,696 | 7,333 | 7,323 |

Every normal check returned zero (10 clean repairs including the two
initial seeds). xfs_repair emitted the regular-image host geometry
warning on tmpfs but completed all phases with no corruption reported.

## Recovery regression

Separate diagnostic modules compiled with XFS_FAULT_INJECTION.
Three independent 512 MiB Linux-created V4 filesystems per tested
release: remote symlink, hard link and rename-with-replacement. Start
with an ordinary V4 RW mount for preparation; then `rw,v4write,stopcommit`
returns EIO after writing the durable transaction, before the modified
home metadata is written. The dirty no-modify checker reports valuable
unapplied log changes. Debian Linux independently mounts RW, replays the
log, verifies target data, inode identity and link counts (or the renamed
source and missing old name), and unmounts. Run `xfs_repair -n` again.
The fault module is not installed or included in bin/.

| Operation | FreeBSD 14.5 commit / Linux replay / clean repair | FreeBSD 15.2 |
|---|---|---|
| 1023-byte remote symlink | PASS | PASS |
| Hard link | PASS | PASS |
| Cross-parent replacement rename | PASS | PASS |

These tests exercise Linux replay of FreeBSD's V4 transactions. They do
not establish recovery of arbitrary Linux transactions under FreeBSD.
One early offline checker attempt on the host's regular workspace
filesystem failed with EINVAL; tests were rerun on tmpfs, including the
initial dirty-log checks. A separate boot-ISO symlink placement error
was corrected by resolving the binary graft paths before boot.

## V5 large native regression

The exact same normal modules were also tested, without rebuilding
a different kernel module, on a fresh native 20 TiB + 32 MiB V5 image
with 81 AGs under each FreeBSD release. The native newfs_xfs executables
are byte-identical to dev14.2. Test the eight requested operations:
creation of V5 itself, RW mount, multi-AG allocation, creation of a
regular file, overwrite, append, shrink/regrow and a sparse payload
beyond 16 TiB. The existing large workload and readback validate all
55 data-bearing files in 55 AGs and the sparse/truncated contents after
FreeBSD remount and independent Linux mount. Four offline repair checks
(format and post-write for both releases) returned zero. Physical
payload in the last AG 80: byte 21,990,232,604,672.

| V5 native 20 TiB + 32 MiB | FreeBSD 14.5 | FreeBSD 15.2 |
|---|---|---|
| Format and first offline repair | PASS | PASS |
| All seven remaining operations, including RW mount | PASS | PASS |
| Remount and Linux readback of all payloads | PASS | PASS |
| Last-AG location and post-write offline repair | PASS | PASS |

### V5 Linux-populated indexed-directory regression

Re-run dev14.2's Linux-created V5 512 MiB image with 325 BMAP extents in
one directory, containing 6,500 original 180-character filenames. Each
normal module creates and populates 16 child directories, renames all
16 in the large parent and performs 32 moves out of and back into the
parent. Inode identity, dotdot, parent link counts, child mode and
payload, and all 6,500 original files are checked after FreeBSD and
independent Linux read-only mounts. Three clean offline checks (seed
and each resulting image). One initial invocation used an incorrect
extra test program option after its rename/move workload; the corrected
invocations start from fresh copies of the original seed.

| Test | 14.5 | 15.2 |
|---|---|---|
| 16 mkdir, 16 same-parent rename, 32 cross-parent moves | PASS | PASS |
| FreeBSD RO remount and Debian repair | PASS | PASS |
| Linux independent readback | PASS | PASS |

All 23 normal/post-recovery offline repair checks (10 V4, 6 V4
recovery, 4 V5 native and 3 V5 directory) returned zero. Six additional
dirty-log checks intentionally reported unapplied changes before Linux
replay. No benchmark was run.

## Reproduce the tests

Use the prepared environment described by tests/v4trim/lab/env.example,
matching FreeBSD sysroots and Debian kernel/modules. Use a new private
work directory on a sparse-capable filesystem supporting files larger
than 20 TiB (tmpfs in the lab). For the normal V4 acceptance tests:

```sh
export ROOT=/path/to/extracted/xfs-FreeBSD-alpha.0.2-dev14.3
export WORK=/path/to/empty/private-work-directory
bash "$ROOT/tests/dev14.3/build.sh"
bash "$ROOT/tests/dev14.3/run-matrix.sh"
```

With xfsprogs installed normally, its distribution-provided
`mkfs.xfs`, `xfs_db` and `xfs_repair` may be used. To reproduce the
minimal Debian 13 build, use `build-debian-tools.sh` and add the
resulting `bin` to PATH. For each fault build, set WORK to a **different
empty directory** and run `build-fault.sh 14.5` (or `15.2`), then
`run-v4-fault.sh remote 14.5`, `run-v4-fault.sh hardlink 14.5` and
`run-v4-fault.sh rename 14.5` with the matching release. The diagnostic
module must never replace the normal installed module.

## Remaining limitations

This version does not claim Linux parity or production safety. Real
`rsync -av` and `rsync -avH` remain unexecuted; use the supplied
`tests/dev14.1/rsync.sh` only in an isolated disposable guest when a
true rsync executable becomes available. The archive test is evidence
for the underlying calls, **not an rsync test**. `-H` is additionally
required for rsync to preserve hard-link groups.

V4 writes remain root-only, on clean internal log v2 volumes with 4 KiB
blocks, 512-byte sectors, 256/512-byte v2 inodes, compatible features
and limited inode attributes. V4 cross-parent directory moves,
directory replacement, indexed-directory final rmdir, open last-link
retirement, general BMAP final retirement, physical DA reclamation,
recursive directory merges, cross-parent free-space tree merges and
complete crash recovery in FreeBSD remain incomplete. Empty INOBT
chunks are retained. The final inode's supported inline extent fork
must fit the bounded allocator transaction; unsupported operations
are refused. No concurrent namespace stress or production-scale
qualification was performed.

The historical V5 and prior V4 data-path tests are part of the archive;
only explicitly listed final-build reruns count as new validation.
No physical disk or GitHub repository was written.
