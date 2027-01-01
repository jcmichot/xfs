# Boundary writes and large directory mutations — alpha.0.2-dev14.2

**ALPHA. Use only disposable regular-file images in isolated, networkless
guests. Never use a production disk or the sole copy of any data.**

## Scope and provenance

The starting point is the private dev14.1 archive, SHA256
`83b243de831bfc117efd1f64eda3217dae29befc738cd202e4047dc7f6e20dd3`.
The previously reported but unarchived V4 boundary-write fix was not
available, so it was reconstructed and tested. No previous release merge
was repeated. Dev14 and dev14.1 code and historical validation are retained.
The native repair utility and installation paths are unchanged.

### V4 extension

The legacy V4 transaction writer changes a single mapped extent, unwritten
extent or gap in one operation. Previously the VFS write loop bounded
writes by existing mappings only below EOF. A large pwrite past EOF could
cross a Linux KEEP_SIZE allocation, a gap or another BMAP leaf and fail
with EIO (or consume part of the caller's write).

The BMAP walker now has an explicit bounded-window mode. It preserves
the normal read semantics but bounds a write beyond EOF by the end of
the current record, the next record or the nearest following subtree
key from any ancestor. A bound at a parent boundary is retained even
when a leaf ends with a hole. Unwritten extents remain zero mappings
for reads but are distinct write windows. Partial EOF blocks remain
isolated, and the previous conservative one-block behavior for holes
and unwritten records below EOF is retained. The change does not
introduce a new on-disk format or enlarge individual V4 transactions.

Also release the GEOM provider when the initial statfs validation fails
during mount. Normal mount/unmount was exercised; no dedicated
fault-injection test of that failure was run.

### V5 directories

Permit same-parent directory rename in DA_NODE and large DA/BMAP
parents using the ftype-aware directory editors. Permit moves of supported
child directories across these parents, including a shortform child with
a regular file inside. The ancestry check traverses mapped directory
parents using the first data block, validates the owner, checksum, tags,
dot and dotdot, and stops at the root or rejects cycles. It does not take
a second inode lock. Parent link counts and the child's parent pointer
are changed in the existing journal transaction. The moved child must
still be a shortform or supported single-block directory; moving an
arbitrary indexed child and directory replacement are not covered.

The initial baseline test (before the V5 changes) established that mkdir
already worked in this particular Linux directory geometry. The new
changes qualify rename and move in addition to creation; they do not
claim a general allocator rewrite.

## Executed tests

Strict amd64 cross-build against matching FreeBSD 14.5 and 15.2 kernel
sources, vnode interfaces and userland. The final normal modules were
loaded in QEMU guests with only a regular raw test image attached.
The host ran Debian 13.7 and xfsprogs 6.13.0; independent Linux guests used
the Debian 13 kernel 6.12.117+deb13-cloud-amd64. Build hashes and full
console/repair evidence are in results/. Compilation was cross-compiled for the native
FreeBSD amd64 ABI, not a buildworld in the guest; the kernel module and native formatter
were executed in the actual FreeBSD guests.

### V4 large-volume matrix

The fixtures were created by Debian mkfs.xfs (crc=0). The 20 TB geometry
matches the supplied physical capacity of 4,882,811,520 data blocks,
19 AGs of nominal 268,435,455 blocks, 256-byte inodes, 512-byte sectors,
ftype=0 and 4 KiB filesystem blocks. The fixture has a 64 MiB internal
log rather than the production log size. The exact 20 TiB fixture uses
32 AGs of 167,772,160 blocks, 512-byte inodes and ftype=1. Each Linux
seed contains one inline-extent file and one 601-extent BMAP file,
both with a four-byte EOF and unwritten allocations beyond 16 TiB.

On each clean image, FreeBSD writes across holes and unwritten extents,
including an unaligned write across a BMAP leaf boundary, overwrites
the resulting data, appends, creates another regular file, truncates
and regrows it and writes a sparse payload above 16 TiB. The new file
must have its inode in the expected final AG. Check data and file sizes,
zero-filled holes, retained prefix and statfs used-inode increment of one.
Clean unmount, read-only FreeBSD remount, independent Linux read-only
mount and content verification, offline Debian xfs_repair -n, and a
raw-image payload check at a physical byte address beyond 16 TiB.

The earlier freebsd-14.5-20tb and freebsd-15.2-20tib logs record the
initial V4-only correction. The final-* logs record all four cases
using the final modules, including the later V5 namespace changes.

The ASan/UBSan host test also exercises a synthetic depth-two BMAP
with extents separated by a gap across different parents. This is
a real invocation of bmap.inc with mocked metadata access, not an
on-disk deep-tree integration test.

| Geometry | 14.5 | 15.2 |
|---|---|---|
| 20 TB V4 / 19 AG / 256-byte inode / ftype=0 | PASS | PASS |
| 20 TiB V4 / 32 AG / 512-byte inode / ftype=1 | PASS | PASS |
| Independent Linux read and xfs_repair -n | PASS | PASS |
| Actual last-AG physical payload above 16 TiB | PASS | PASS |

For the 20 TB geometry statfs reports 3,906,249,216 potential inode
slots, matching the supplied volume geometry, and 25 allocated inodes
in use after the test. For the 20 TiB geometry it reports 2,147,483,648
potential slots and 38 used. These are synthetic fixtures, not a
simulation of all 109 million in-use production inodes or the
production free-space fragmentation. A contiguous allocation can
still fail on unsupported or highly fragmented layouts. No production
disk was read or written.

### V5 Linux-populated large directories

Linux created a 512 MiB V5 image with four AGs, 7,137 original filler
files, 6,500 of which are 180-character names with 8 KiB payloads in
one large indexed directory. xfs_db reports its BMAP as 325 extents,
forkoff=24. Independent copies of that seed were mutated by the two
final normal modules. Create 16 subdirectories with non-empty child
files; verify permissions, parent identity and parent link count.
Rename all 16 to longer names in the large parent; move each out
to a shortform parent and back (32 moves), checking inode identity,
both parent counts, dotdot, and child payload. Clean unmount and
read-only remount; verify all children and all 6,500 original payloads
on FreeBSD and Linux. Debian xfs_repair -n returned 0 for each image.

| Operation | 14.5 | 15.2 |
|---|---|---|
| mkdir and child creation in 325-extent directory | PASS | PASS |
| 16 same-parent subdirectory renames | PASS | PASS |
| 32 cross-parent subdirectory moves | PASS | PASS |
| Parent link counts, child identity and dotdot | PASS | PASS |
| FreeBSD read-only remount and all 6,500 original files | PASS | PASS |
| Linux independent readback and Debian repair | PASS | PASS |

These tests do not establish that moved directories with their own
large DA/BMAP are supported, nor replacement of an existing directory,
unrestricted AG selection or concurrent rename correctness.

### V5 native large-volume regression

Each native FreeBSD formatter created a **20 TiB + 32 MiB** disposable
V5 image, with 81 AGs and a short last AG of 8,192 filesystem blocks.
The final kernel modules performed the previously supplied
tests/large/exercise.c workload: create a multi-megabyte file, overwrite
across EOF, append, shrink and regrow, write a sparse payload beyond
16 TiB, and create 55 data-bearing files in separate allocation groups.
A new independent readback program verifies every payload, including
the truncated prefix and zero-filled range, after FreeBSD remount and
on Debian Linux. The raw mapping audit found 55 data-bearing files in
55 AGs, including AG 80 at physical byte 21,990,232,604,672 on each
image. Repair returned 0 after native formatting and after mutation.

| Operation | 14.5 | 15.2 |
|---|---|---|
| Native newfs_xfs | PASS | PASS |
| Mount RW, multi-AG allocation and file creation | PASS | PASS |
| Overwrite, append and extension | PASS | PASS |
| Truncate and sparse writes | PASS | PASS |
| FreeBSD remount and independent Linux readback | PASS | PASS |
| Offline Debian repair and physical last-AG check | PASS | PASS |

Tests demonstrate these specific V5 operation profiles, not unrestricted
Linux parity. The native newfs_xfs feature and geometry profile remains
narrower than Linux mkfs.xfs.

## Reproduction

The test runners require the prepared FreeBSD sysroots, matching vnode
headers, Debian kernel/modules, BusyBox, QEMU, genisoimage, clang/LLD
19 and xfsprogs, as documented in tests/v4trim/lab/env.example. Set
ROOT to this source tree, WORK to a **new private scratch directory**,
D to the prepared sysroot parent, and LINUX_KERNEL, LINUX_MODULES and
BUSYBOX to the matching Debian guest files. Put corresponding tools
in PATH. All image names are relative to WORK and must be regular
files (not symbolic links or device nodes).

```sh
bash "$ROOT/tests/dev14.2/build.sh"

# Linux prepares the V4 image; use the actual second BMAP key from
# the seed geometry log, not a hard-coded guessed key.
bash "$ROOT/tests/dev14.2/run-window.sh" seed v4-20tb 18 32 \
  19999995985920 268435455 256 0
boundary=$(sed -nE 's/^2:\[([0-9]+)\].*/\1/p' "$WORK/v4-20tb-seed.geometry")
bash "$ROOT/tests/dev14.2/run-window.sh" write v4-20tb 18 32 \
  14.5 v4-14.5 "$boundary"
bash "$ROOT/tests/dev14.2/run-window.sh" read v4-20tb 18 32 \
  linux-v4-14.5 "$boundary"

# Make an independent disposable image for the other release.
# Exact 20 TiB V4 seed parameters:
# 21990232555520 167772160 512 1; AG=31, inode_shift=31.

bash "$ROOT/tests/dev14.2/run-directory.sh" seed v5-directory
bash "$ROOT/tests/dev14.2/run-directory.sh" write v5-directory 14.5 \
  v5-directory-14.5 '/directories rename' read
bash "$ROOT/tests/dev14.2/run-directory.sh" read v5-directory \
  v5-directory-linux read

bash "$ROOT/tests/dev14.2/run-v5.sh" format native-v5 14.5 native-format
bash "$ROOT/tests/dev14.2/run-v5.sh" write native-v5 14.5 native-write
bash "$ROOT/tests/dev14.2/run-v5.sh" read native-v5 native-linux
```

All test programs run inside disposable guests with the
/XFS_DISPOSABLE_GUEST marker. The large-volume fixtures are sparse
regular files; ensure the storage backend supports sparse files.

## Remaining restrictions

A real FreeBSD rsync executable/package was not found in the prepared
workspace, so rsync -av/-avH was not executed. The dev14.1 acceptance
script remains available and syntax checked, and the earlier pax,
symlink and hard-link evidence is retained as historical validation.
The dev14.2 direct system-call tests are not a substitute for rsync.

V4 symbolic and hard-link mutation, V4 mkdir/unlink/rename, V5 final
open-inode removal, directory replacement, unrestricted RMAP/INOBT/FINOBT
mutations, arbitrary feature combinations and complete Linux-compatible
log recovery remain unqualified or unsupported. The V4 20 TB production
geometry is covered at the addressing and selected allocation level,
not with 84–109 million live files or a nearly exhausted final AG.
No production use, performance claim or full Linux conformance claim
is made. No GitHub writes.
