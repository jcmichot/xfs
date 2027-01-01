# Metadata and inode accounting regression

- Strict cross-build of the complete kernel module for FreeBSD 14.5 and
  15.2 amd64, using each release's kernel sources and vnode headers.
- Disposable 512 MiB native V5 filesystem, 4 AGs, 4 KiB blocks,
  512-byte inodes, 25% maximum inode allocation.
- In the guest, create a temporary file with mkstemp, then fchmod, write,
  fchown, fchmod again, futimens, close and rename.
- Create a directory and 66 empty regular files to force inode chunk
  allocation. Verify statfs reports exactly 66 additional used inodes.
  Unlink one and verify that the used count decreases by one.
- Set directory mode, owner, group, timestamps and root timestamps;
  verify metadata and file contents before and after read-only remount.
- Independently inspect the superblock and file metadata using Linux
  xfs_db, and check the unmounted image using Linux xfs_repair -n.
- fault.sh is an additional crash-recovery regression for a separate
  fault-injection build; it was not validated for this snapshot.

Only run on a disposable disk image in an isolated VM. The full rsync
application was not exercised. V4 mode/ownership/timestamp writes, ACL
changes, set-ID bits, BSD file flags, symlinks and combined truncate plus
metadata requests remain outside the supported metadata update profile.
The statfs implementation reads the same superblock layout on V4 and V5;
the new accounting regression here covers V5.


## Results

FreeBSD 14.5: normal guest test passed. See 14.5-results.txt, including
the independent read-only Linux checker. QEMU was terminated by the
environment only after the clean filesystem unmount and success marker.
FreeBSD 15.2: strict build passed; repeated guest runs were interrupted
before the test completed. No runtime or repair result is claimed.
