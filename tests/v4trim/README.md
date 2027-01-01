# Large V4 BMAP truncation — alpha.0.2-dev13

**ALPHA. Disposable regular image files in isolated, networkless guests
only. Never attach a production disk, even read-only.**

Development base is the verified installation maintenance snapshot
`alpha.0.2-dev12.2`, SHA-256
`56f415fb23470eb49d49963ab099bc84fa97266d3171a8c90d9f813914509b35`.
The dev12.1 warning fix and dev12.2 installation changes are retained.
The V5 formatter and native GEOM repair sources and executables are
unchanged. In parallel, dev12.3 was delivered (SHA-256
`a34e5fb1304df9429fac1df9c13046f36dcbe0c27f58a60fa29f01341cbdf4ee`).
It is integrated in the final tree, including V5 metadata-only updates,
inode usage reporting, and its own historical tests. Relative to dev12.3,
only `src/create.inc`, `src/legacy.inc` and new `src/v4trim.inc` differ.
Both normal and fault cross-builds pass the strict warning set recorded
in `tests/legacy/cross-build.sh`, before and after the integration.
The long-running two V4 cases described below used the pre-integration
modules, whose hashes are retained separately. The final modules ship
with dev12.3 included; their exact hashes are in `results/build-hashes.txt`.
The V4 trim implementation itself is unchanged by the integration.

## Implementation

The V4 resize path is separate from the existing allocation/write path.
For shrink, descend the rightmost BMAP path and release at most 32
suffix extent records per transaction (reduce the budget on a staging
limit). The lower-level page's left peer is found via the real parent
path, including a different parent when necessary. Validate the peer's
low key, bounds, level, physical location and reciprocal sibling links.
Merge records when possible; otherwise redistribute them and propagate
the updated low key up the appropriate ancestry. A merge removes the
last child from its parent and repeats the balancing operation at the
next level. A sole small external root child is copied into the actual
inode fork; a sole small leaf becomes inline extents. A completely
empty tree becomes a zero-extent fork. Preserve the inode attribute-fork
boundary. Drop retired BMAP buffers from the staged-write list before
returning their physical blocks to the BNO and CNT free-space indexes.
The inode size, extent count, data and metadata block accounting, and
allocator updates share each transaction.

The next intermediate EOF covers all retained initialized extents.
Unwritten extents beyond EOF are supported by the existing decoder.
A later error after successful suffix commits can leave a valid but
partially truncated file; the vnode and pager are refreshed to the
committed size. This is not an all-or-nothing multi-transaction truncate.
Growth does not discard Linux KEEP_SIZE preallocation; it zeros the
old partial EOF block before extending the logical size.

Current restrictions still include the 48-buffer V4 journal budget,
maximum path height nine, unsupported V4 feature/geometry combinations,
non-root writes and multi-link inodes in the write gate, general
interior BMAP deletion, directory unlink/rename, full directory tree
reclamation, full native Linux journal replay and deeper metadata
mutation. This is right-edge contraction, not arbitrary BMAP deletion.

## Executed 20 TB case — FreeBSD 14.5

Linux creates a regular sparse image with exactly 19,999,995,985,920
bytes, 19 AGs of nominal 268,435,455 blocks, 256-byte inodes, 4 KiB
blocks, 512-byte sectors, ftype off and a 64 MiB internal log v2.
The geometry matches the supplied volume's data area, but this smaller
log and synthetic namespace are not a clone of its production data.
Linux creates `/d18/fragment` with one low block and 70,000 separated
nine-byte writes at logical offsets beginning at 16 TiB. Linux also
creates one-block initialized data plus 64 KEEP_SIZE unwritten blocks
in `/d18/preallocate`. Linux's speculative allocations mean that the
fragment has 139,999 extents (69,998 unwritten) and 564 BMAP pages.
The root has three external internal children. Debian's nonmodifying
repair check and a separate raw BMAP audit pass before FreeBSD testing.

FreeBSD verifies the original content and shrinks to 35,000 high-offset
records, then to 601. The first 512 MiB guest was killed before making
changes; a retry on the original disposable fixture with 256 MiB
completed the requested on-disk truncate, but the host killed the VM
before a clean shutdown. The raw audit confirmed the resulting
69,999-record two-child root, and the initial `xfs_repair -n` correctly
reported a dirty log. Linux was able to replay the journal and verify
all 35,000 surviving high-offset records and all intervening holes;
a first Linux replay guest was also killed before clean shutdown, and
the second replay completed. The independent clean post-replay repair
and audit pass. These are actual recovery cases, not a claim that the
kernel provides arbitrary native Linux recovery.

FreeBSD 14.5 then shrinks to 601 high-offset records (1,201 total
records including unwritten records and the low block), reduces the
root from level two to one and remounts read-only to check all contents.
It then truncates to one high-offset record, extends the partial block
and checks zero filling, truncates to 123 bytes, grows to 8192 bytes and
checks zeros, and truncates both files to zero. Growth of the preallocated
file preserves its original block count before initialization, and the
final truncate releases every block. Both further FreeBSD guest stages,
all offline checks and independent Linux final readback pass.

| State | BMAP records | Data blocks | BMAP blocks | Root level | Global free blocks |
|---|---:|---:|---:|---:|---:|
| Linux seed | 139999 | 139999 | 564 | 2 | 4882654355 |
| FreeBSD shrink, Linux replay | 69999 | 69999 | 286 | 2 | 4882724633 |
| FreeBSD shrink to 601 high-offset records | 1201 | 1201 | 7 | 1 | 4882793710 |
| Both files empty | 0 | 0 | 0 | 0 | 4882794983 |

The global free-block count increases by **140,628**, exactly the initial
fragment's 140,563 data and BMAP blocks plus the preallocated file's 65
blocks. The selected data extent is at byte offset 19,791,784,865,792,
in AG18, beyond 16 TiB. The raw audit checks all low keys, sibling links,
record ordering, nonoverlapping physical ranges, initialized extents
within EOF, page occupancy and exact inode block accounting.

## Executed 20 TiB case — FreeBSD 15.2

Linux creates a 21,990,232,555,520-byte regular sparse image with 32 AGs,
nominal AG size 167,772,160 blocks, 512-byte inodes, ftype on, 4 KiB
blocks, 512-byte sectors and a 64 MiB internal log. One low write and
35,000 high-offset records produce 69,999 extents and 286 BMAP pages
in `/d31/fragment`. The initial encoded inode is 66,571,993,153 with
a two-child level-two root. The last mapped physical byte offset is
21,303,325,659,136 (above 19 TiB, in AG31). The Linux seed repair and
independent audit pass.

A first FreeBSD guest was killed during original readback; the image's
geometry remained unchanged. The second guest samples 1,024 original
records, truncates to 601 high-offset records, verifies all remaining
bytes and holes, unmounts and remounts read-only to verify again.
The root contracts from level two to one: 1,201 extents and seven BMAP
pages. The guest completes, and Debian repair returns zero. The host
runner was edited during this long guest invocation, producing a shell
parse error after the successful check; the clean image was audited
and repair independently repeated before the next guest. The raw logs
retain this harness diagnostic; it is not a filesystem failure.

The next FreeBSD 15.2 guest performs the same partial-EOF growth,
zero-fill, final inline contraction and KEEP_SIZE preallocation tests as
14.5. Both files become empty with zero allocated blocks; the read-only
remount, offline Debian repair and raw audits pass.

| State | BMAP records | Data blocks | BMAP blocks | Root level | Global free blocks |
|---|---:|---:|---:|---:|---:|
| Linux seed | 69999 | 69999 | 286 | 2 | 5368622001 |
| FreeBSD shrink to 601 high-offset records | 1201 | 1201 | 7 | 1 | 5368691078 |
| Both files empty | 0 | 0 | 0 | 0 | 5368692351 |

The global free-block count increases by **70,350**, exactly the initial
fragment's 70,285 data and BMAP blocks plus the preallocation file's 65.

Debian 13 independently remounts the final clean image read-only and
confirms both files are zero-length and have no allocated blocks.


## V5 regression and integration boundary

The pre-integration 14.5 module completed a fresh native V5 format and
standard read-write workload on a disposable 20 TiB + 32 MiB image.
The guest performed create, overwrite, append, shrink, high-offset sparse
write and allocation in 55 distinct AGs. A separate raw check validated
all 55 data payloads, including AG80 at physical byte 21,990,232,604,672.
The shortened last AG contains 8192 blocks. Debian 13 `xfs_repair -n`
returned zero after clean unmount. The corresponding 15.2 guest was
killed by the host after formatting; no success claim. The planned
independent Linux readback of this V5 run was not reached. Earlier V5
reports remain historical, not new results.

After merging dev12.3, the normal and fault variants of the final code
were again compiled and linked for each release. A final large V5 15.2
run reached native format and mount, but the host killed the VM before
the workload completed. Its offline check reported a dirty journal, not
a clean repair verdict. Smaller 512 MiB metadata regression attempts on
both releases were also killed by the host (including a retry at 160 MiB).
No completed final integrated runtime test is claimed from those attempts.
The V4 large tests above and the dev12.3 metadata tests therefore belong
to the two pre-integration builds. A native 14.5 `make` attempt booted
FreeBSD successfully but was killed before completing compilation; the
15.2 native CD attempt was blocked by an incomplete boot image. Native
make is not validated in this snapshot. Cross-build success is separate.

## Reproduction

Use a disposable regular-file laboratory on Debian 13 with matching
FreeBSD 14.5/15.2 amd64 kernel/source/userland trees, QEMU, `clang-19`,
`ld.lld-19`, xfsprogs, Linux kernel/modules and static BusyBox. Copy
`lab/env.example` to `env` in a scratch working directory and adjust the
paths. Put the absolute disposable test directory in `dev13-dir`, and
extract this archive into its `alpha` subdirectory. `lab/build` creates
normal and fault modules and test binaries; `lab/runner` creates and
uses only regular, non-symlink fixtures. `lab/v5-regression` exercises
the native formatter and standard V5 operations; `lab/metadata-regression`
exercises the dev12.3 metadata workload. `lab/native-build` is a separate
native build test. All guests are networkless; no host providers are
attached. Run `audit.py IMAGE /d18/fragment` (or `/d31/fragment`) only
when the fixture is offline. The archived reports, map samples and
hashes in `results/` distinguish actual success markers from interrupted
runs. The source-only integration patch in `results/dev12.3-integration.patch`
can be reversed on a separate copy to reproduce the earlier test build;
it must not be used to replace current user work. Example commands,
from the scratch working directory after configuration and build (set
`SOURCE` to the absolute path of the extracted `alpha` directory):

```sh
bash "$SOURCE/tests/v4trim/lab/runner" seed case20tb 18 32 19999995985920 268435455 256 0 70000
bash "$SOURCE/tests/v4trim/lab/runner" stage-sample case20tb 18 32 14.5 stage1 70000 35000
bash "$SOURCE/tests/v4trim/lab/runner" stage-sample case20tb 18 32 14.5 stage2 35000 601
bash "$SOURCE/tests/v4trim/lab/runner" finish case20tb 18 32 14.5 final 601
bash "$SOURCE/tests/v4trim/lab/runner" empty case20tb 18 32 linux-final
```

Substitute `case20tib 31 31 21990232555520 167772160 512 1 35000`
for the seed arguments and `15.2` for the release to replay the binary
capacity case, omitting the first shrink to 35000. These regular sparse
images require far less actual storage than their advertised capacity,
but the laboratory must still have sufficient RAM and backing space.
Do not treat the synthetic evidence as production-volume qualification.
