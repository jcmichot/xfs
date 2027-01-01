# Large legacy DIR2 directories — alpha.0.2-dev12

**ALPHA. Disposable regular image files in isolated, networkless VMs
only. Never attach a production disk, even for read-only qualification.**

Development base: verified `alpha.0.2-dev11` tarball,
SHA-256 `fa17f795c422013f3e035a119a4f935795647f5bb7c1ce85083cd75e1a05d294`.
The `newfs_xfs` executables are byte-identical to dev11. Native GEOM
`xfs_repair` sources and executables are unchanged. Only five kernel
source files changed: `index.inc`, `v4bmap.inc`, `v4dir.inc`, `v4node.inc`
and `xfs.c`. No benchmark, physical device, production data or GitHub
publication was involved.

## Implementation

For V4 name lookup, use the on-disk DIR2 hash tree (legacy 16-byte
header), not a full scan of all directory data blocks. Check key order,
root links and the selected child's high key; traverse linked LeafN
pages when equal hashes extend to the next leaf. Readdir continues to
enumerate the directory's data blocks.

For creation in a node directory, retain the path from the fixed
logical root to the selected leaf. Compact stale hash entries, split
full pages, maintain reciprocal sibling links, update parent high
keys recursively, and promote the fixed root into the next level when
full. Newly allocated index pages use free logical page numbers,
including holes. XD2F free-space summaries cover 2,040 data pages each.
Find a sufficiently large data free range, then a summary hole, then
grow the data area. Create additional summary pages and account for
valid and used entries separately. Existing Linux-created holes can be
reused. The original Leaf1 and shortform conversion paths remain.

Large V4 directory BMAP forks no longer use a whole-fork seven-leaf
builder. The new directory pages are kept in a small overlay, then
inserted in selected BMAP branches of the mutable inode root with the
existing recursive BMAP split routine. Directory index and free-space
summary extents intentionally have logical offsets beyond directory
EOF; the physical addresses are validated separately. All staged changes
share the inode-create transaction. The 48-buffer V4 transaction limit,
4 KiB directory block write geometry and existing feature restrictions
remain; this is not unlimited mutation under every workload.

## Linux fixtures and independent checks

All large V4 fixtures are created under Debian 13 with 256-byte inodes,
4 KiB blocks, 512-byte sectors, CRC off, ftype off, 64 MiB internal log.
The 20 TB geometry has 4,882,811,520 data blocks and 19 AGs of nominal
268,435,455 blocks, matching the user's data geometry. The 20 TiB
geometry has 32 AGs of 167,772,160 blocks. The last directory is in AG18
or AG31, respectively, and its inode exceeds 32 bits. These fixtures
use a deliberately smaller journal than the prior exact-profile dev11
2,038 MiB journal test. The dev11 evidence is retained in
`../production-v4/`, not represented as a fresh dev12 result.

The `audit.py` independent reader uses xfs_db's decoded AG coordinates
and read-only `pread` on a regular image (no device). It checks every
reachable DA page, reciprocal siblings at each level, high separator
keys, hash records and stale counts, every XD2F covered page against its
best-free length, and the number of mapped data/index pages. Debian 13
`xfs_repair -n` is also run after each write/replay phase. The audit is
not a general filesystem repair utility.

### 260,000 long names on Linux 20 TB

Linux creates 260,000 regular files with 220-byte deterministic names
in `/d18`. The actual directory root has two internal DA levels and
the inode BMAP has height two, with 3,233 input extents. Both kernels
mount RW, sample 1,024 original names, create 1,000 additional names
and write/flush distinct payloads, unmount and remount RO to verify
all newly-written data. There is a Debian offline check after each
kernel. The final inode BMAP has 3,363 extents. The independent audit
finds 262,000 file names, 15,412 mapped data pages and eight XD2F pages.
Linux enumerates and checks every deterministic filename (not simply
an aggregate count), samples seed inodes and verifies every new payload.
Both FreeBSD versions enumerate the full directory as well. The actual
physical maps place the selected new file data in AG18 beyond 16 TiB.

### XD2F creation at exactly 2,040 data pages on Linux 20 TiB

Linux creates 34,678 files with 220-byte names in `/d31`, filling the
first XD2F summary's 2,040-page address range. The 14.5 kernel creates
300 new files and allocates the second summary at logical directory
block 16,777,217. The 15.2 kernel creates another 300. Both kernels and
Linux read back the contents; both offline checks pass. After both
kernels the directory contains 35,278 names, 2,076 mapped data pages,
584 extents and two XD2F pages. The new summary covers `firstdb=2040`,
`nvalid=36`, `nused=36`. Actual new data physical maps are in AG31.

### One million long names, 20 TiB

Linux creates exactly 1,000,000 distinct 220-byte names in `/d31`,
on a separate 21,990,232,555,520-byte sparse image (32 AGs, nominal
167,772,160 blocks per AG, 256-byte inodes, 4 KiB blocks, 512-byte
sectors, ftype off, 64 MiB internal log v2). The inode number is
133,143,986,304. This is the same 20 TiB geometry family as the
summary-boundary case, not a sector-for-sector copy of the supplied
production disk. The initial DA root is level two with eight children;
the inode BMAP root is level two and describes 3,502 extents.

FreeBSD 14.5 and 15.2 sequentially mount the same image RW using
`v4write`. Each samples 1,024 distributed original names, then
creates, writes and fsyncs 1,000 different 220-byte names. Both
unmount, remount read-only, verify every new payload and enumerate
all one million original names (including duplicate detection and
exact name reconstruction). Offline Debian xfs_repair -n passes
after each kernel. The BMAP extent count rises from 3,502 to 3,567
to 3,632. The final independent audit checks all 2,741 LeafN pages,
eight internal nodes, root, sibling links, high keys, 58,942 mapped
data pages and 29 XD2F pages. There are exactly 1,002,000 live file
names, excluding dot and dotdot. Selected payloads of both kernels
map to the final AG31 at byte offsets 21,303,352,479,744 and
21,303,357,108,224 (about 19.375 TiB). This verifies on-disk files
well beyond 16 TiB, not only a large virtual capacity. Debian 13
independently mounts the clean image read-only and validates every
one of the 1,002,000 names and verifies the 2,000 new payloads plus
a sample of 1,024 original files. All independent audits pass.

### Holes freed by Linux and reused by FreeBSD

Clone the preceding 20 TiB image. Linux removes 200 consecutive seed
names, physically freeing 11 directory data pages and leaving stale
hash slots. `xfs_repair -n` and the independent metadata audit pass.
Each FreeBSD version then creates 80 names of 255 bytes, writes and
verifies payloads, and unmounts. Both offline checks pass. The logical
directory size stays 8,503,296 bytes while mapped data pages increase
from 2,065 to 2,075; thus ten of the eleven holes are reused without
growing EOF. Linux independently checks the new names and payloads,
previous payloads and absence of all 200 deleted names. This is reuse
of pages freed by Linux, not a claim that V4 deletion itself is supported.

### Physical root promotions, short names

Linux creates 175,000 20-byte names in `/d18`. The actual root is level
one containing exactly 510 children; LeafN logical block 8,388,671 is
full with 510 records and hash range `(3193757414, 3201809224]`.
Two independent clones are mounted by 14.5 and 15.2. Each creates 1,000
more names (20 and 22 bytes respectively). Both roots grow to level two
with two children. Both independent offline and Linux name/payload
checks pass, and the raw metadata audits validate all sibling links and
high keys. The first attempt's negative-lookup test used a prefix
longer than a 20-byte name; it stopped before creation. Its transcripts
are retained; the corrected harness uses `absent` and fresh clones.

### Interrupted root promotion

Two fresh clones of that same clean, full-root image are used. Select
`a14` index 569 at length 20 and `a15` index 52 at length 22, whose
hashes fall in the full leaf. The fault modules return EIO after staging
the namespace transaction, before home writes. The first harness
expected the single-record `COMMIT durable` console marker; this
larger transaction uses the multi-record chain emitter, which does not
print that marker. The first dirty image's non-modifying repair
transcript shows valuable pending metadata. Linux recovery then
independently finds the newly-created zero-length file and the
promoted two-level root, enumerates all 175,000 original seed names,
and unmounts. Both replayed images pass the Debian offline checks and
raw audits. These are specific native Linux recovery cases; neither
complete native replay of arbitrary Linux journals nor crash recovery
of every possible transaction is established.

## Final-build regression matrix

The same final module builds passed sixteen additional offline checks:

- Eight V4 cases: both capacities (20 TB and 20 TiB) on both releases,
  with normal 1,050-file and data/mapping cases and four injected-fault
  cases recovered by Linux. Physical payload checks cover addresses
  beyond 16 TiB and the last AG.
- Four default Linux V5 cases: both capacities on both FreeBSD releases.
- Four native V5 formatter cases: 2 GiB + 32 MiB and 20 TiB + 32 MiB
  on both releases, followed by FreeBSD file operations and independent
  Linux readback.

All were checked offline by Debian 13 xfs_repair 6.13.0 with `-n`.
The individual transcripts are in `results/v4` and `results/v5`.
Including the twelve new directory cases above (two kernel checks
for each of the 260,000-name, summary-boundary, million-name,
Linux-freed-hole, root-promotion, and interrupted-promotion scenarios),
there are 28 successful post-mutation or post-Linux-replay offline
checks. Linux seed preparation checks and dirty-log diagnostics are
not counted in this total.
These are bounded regression scenarios rather than a complete Linux
conformance test suite.

## Reproduction and limits

`exercise.c` is compiled natively for Debian and cross-built as a
FreeBSD guest binary. The included `lab/` scripts record the test
sequences; adapt `env.example` for the prepared FreeBSD 14.5/15.2
amd64 kernel headers and userland roots, QEMU, matching Debian kernel,
static busybox, xfsprogs 6.13.0, genisoimage, Clang/LLD and GCC. Use
fresh scratch regular images only. The runner's device names are the
isolated guests' virtual disks. Host-side path guards, `O_NOFOLLOW`,
and `/XFS_DISPOSABLE_GUEST` prevent accidental execution against a
real device. The initial 20 TB seed repair budget of 2,200 MiB was too
small (required 2,378 MiB); the successful rerun used 2,800 MiB without
modifying the filesystem. Results retain this diagnostic.

The new code supports creation and lookup in the tested multilevel
V4 directory formats; it does not implement V4 unlink/rename, general
DA merge/contraction, reclamation of directory data or summary blocks,
or all possible V4/V5 BMAP, allocator and feature geometries.
The existing V4 and V5 limitations documented in the main README
and previous release notes continue to apply. The test data do not
represent a full copy of the user's millions of production inodes.
