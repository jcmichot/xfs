# Link and namespace regression — alpha.0.2-dev14.1

**ALPHA. Use only disposable disk images or a dedicated scratch disk in
an isolated test system. Never test on production storage.**

## Scope

Base: dev14 archive SHA256
`f15fb0becac5c8f03e0f9fae1092775cd8d70340e0255b5cefd63f9bccdf4e25`.
No change to the on-disk XFS format, native formatter or installation
paths. Previous development test records remain historical evidence.

- Add V5 VOP_SYMLINK and VOP_LINK.
- Encode the correct XFS ftype in shortform, block, leaf and node data
  records, including name replacement and physical entry relocation.
- Store short symlinks inline (up to 336 bytes in a new 512-byte inode).
  Store longer targets up to 1023 bytes in one CRC-protected XSLM
  remote block. The payload is flushed before the name becomes
  reachable in the transaction. If a parent grows in the same commit,
  stage the two allocator updates in different allocation groups.
- Physical links share the inode, including its data, timestamps,
  permissions and ownership; a new name does not allocate an inode.
  Link-count-only operations write the directory and inode in one
  journal transaction, without editing INOBT or FINOBT. Non-final
  removal also works with a live open regular-file descriptor.
- Rename symbolic links or multiply linked regular files, including
  across different parents and replacement of a multiply linked
  victim. Update both the destination inode number and ftype.
- Reclaim the final reference of an inline symlink or a supported
  single-block remote symlink. Existing regular-file reclaim remains
  bounded by the previous allocator restrictions.

## Executed tests

Strict amd64 cross-build of the complete module and utilities using
matching FreeBSD 14.5 and 15.2 kernel source, headers and userland.
The normal modules from those builds are included in bin/.

Each final normal module was loaded in a separate QEMU FreeBSD guest.
Two independent image types were tested with each release:

1. Native 512 MiB V5 image, formatted by the supplied newfs_xfs,
   four AGs. Populate five directories with 3,037 filler files.
   Exercise shortform-to-block promotion during remote symlink
   creation and hard-link creation, then the five-directory link
   workload. Copy a real mixed tree using FreeBSD pax -rw -pe and
   check payload, symlink targets, hard-link identity, mode and mtime.
2. Independently copied Linux-created 512 MiB V5 image, with 7,137
   original filler entries, including the 6,500 populated files and
   325-extent BMAP-backed large directory carried from dev14.
   Exercise the same link workload in shortform, block, leaf, node
   and large indexed parents.

In each parent the C test verifies relative and absolute dangling links,
link metadata (lchown and no-follow timestamps), hard links to symlinks,
same-parent and cross-parent rename, replacement of a different file
type, writes and truncation through a regular-file alias, inode identity,
link counts, mode sharing, non-final unlink with an open descriptor,
and replacement of a multiply linked target without losing the other
name. It tests target lengths 336, 337 and 1023 bytes and verifies the
persisted symlinks and physical link pairs after clean read-only remount.

| Test | 14.5 | 15.2 |
|---|---|---|
| Strict build and kernel module load | PASS | PASS |
| Native image: all five link workloads | PASS | PASS |
| Native image: simultaneous shortform promotion | PASS | PASS |
| Native image: pax archive copy | PASS | PASS |
| Native image: clean remount and repair | PASS | PASS |
| Linux-created image: all five link workloads | PASS | PASS |
| Linux-created image: clean remount and repair | PASS | PASS |
| Debian 13 Linux 6.12.117: read/write mount of Linux-created image after FreeBSD | PASS | PASS |
| Linux readback of pairs and remote targets; unlink both names and symlinks | PASS | PASS |
| Debian xfs_repair -n after Linux mutation | PASS | PASS |

All eight clean offline repair checks return 0: four normal FreeBSD
images, two Linux-modified images and the two post-recovery images
described below. The regular-file images were
offline during repair. Initial native guest attempts completed the link
and promotion tests but lacked the touch executable in the boot ISO;
the final reruns included touch, stat and readlink and completed pax
and read-only remount. The initial harness error was not an XFS error.

## Recovery

A separate FreeBSD 14.5 fault-injection build used the same source
and the experimental stopcommit mount option. It stops after the
durable journal commit and before writing home metadata. The
remote symlink test committed a 1023-byte target. The original repair
of the dirty image warned of unapplied log changes. Linux replayed
the log, verified the target, removed it, then unmounted and passed
offline repair. A second fault fixture interrupted creation of a hard
link to a regular file. Linux replay restored both names with the same
inode number, correct payload and link count of two; Linux then
removed the names and offline repair returned 0. Both dirty images
showed the expected pending-log warning before replay. These are two
specific interrupted-creation tests, not general recovery
qualification. The fault module is not installed
or included in bin/.

## Running the tests

Build links.c with a native C compiler or matching cross sysroot. The
direct test is intended for a dedicated guest with
/XFS_DISPOSABLE_GUEST and the five test parents under /mnt. It is not
a utility for an arbitrary mounted filesystem. Use the dev14 rename
test seed mode to prepare native images, then the scripts guest.sh or
native.sh in the corresponding disposable guest. Linux mode linux-rw
verifies and removes the persisted link pairs; use a copy of the
tested image if the readback evidence must be retained.

The actual rsync binary was not available in the isolated FreeBSD
guests. The above uses actual system calls and pax, not a simulated
rsync success. Run `sh tests/dev14.1/rsync.sh /xfs` on a dedicated
scratch XFS mount with rsync installed to test real rsync -av and -avH,
two copy passes, a large directory and a checksum dry run. The script
retains its new source and destination directories for diagnosis.
It has been syntax checked, not run against real rsync here.

## Remaining restrictions

The write profile remains experimental and restricted to supported
V5 geometry, inode, directory and allocator layouts. V4 symlink
reading is retained; V4 symbolic and physical link mutation is not
implemented here. Root-only mutation, unsupported populated attribute
forks, set-ID or special inode flags, unsupported AG roots and
unsupported layouts remain restricted. The final unlink/replacement
of an inode with active references may return EBUSY rather than use
Linux's deferred unlinked-inode lifecycle. A remote link needs a
supported AG for its data block; simultaneous parent allocation needs
a second compatible AG. The remote deletion implementation handles
only the one-block initialized layout. Targets beyond the FreeBSD
MAXPATHLEN limit are rejected. FreeBSD replay of all newly generated
journal transaction classes has not been qualified. There is no
production or unrestricted Linux interoperability claim.

The console and repair evidence is in results/. No GitHub writes.
