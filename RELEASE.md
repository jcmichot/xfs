# Release notes

## alpha-0.3 — 2027-01-02

Second public experimental source snapshot, incorporating the private
alpha.0.2 development series through its final directory-allocator revision.

- Support selected Linux XFS V4 and V5 profiles natively on FreeBSD 14.5
  and 15.2 (amd64), with 64-bit addressing and tested 20 TB / 20 TiB
  geometries, including the last allocation group.
- Extend regular file creation, overwrites, append, truncation, sparse
  writes, unwritten extent conversion and selected BMAP edits.
- Support selected multi-AG inode and block allocations, high inode
  numbers, inode tree and reverse-map updates.
- Implement supported directory creation, removal, rename and cross-parent
  moves; symbolic and hard links; persistent orphan chains for open-file
  unlink and replacement in qualified layouts.
- Reclaim V4 DIR2 data, index and summary blocks; join across parents,
  contract DA roots, and shrink small Leaf1 directories to block and
  shortform formats.
- Add V5 live cross-parent DA joins, internal node retirement, root
  contraction, dense LeafN-to-Leaf1 conversion and summary reclamation.
  Support all 505 records in a CRC-enabled 4 KiB single-leaf V5 free-space
  tree, eliminating the old 121-record implementation cap.
- Extend interoperable metadata log transactions; test selected interrupted
  commits and partial home writes by replaying the journal with Linux.
  General native recovery is still incomplete.
- Provide the native V5 formatter, separately licensed native xfs_repair
  source port, standard module/utility install, reproducible probes and
  an updated Linux compatibility matrix.

See [README.md](README.md) and [the validation report](tests/dev14.12/README.md)
for qualified operations, limitations and safety restrictions. There is
**no production safety guarantee**, and unrestricted Linux parity is not
claimed. Native formatter and repair engine sources are unchanged from the
preceding validated private snapshot.

## alpha.0.1

First public experimental XFS V5 kernel module and native formatter,
targeting FreeBSD 14.5 and 15.2. Read, write, journaling and recovery
support were incomplete. This version was intended only for research,
development and disposable-image testing.

