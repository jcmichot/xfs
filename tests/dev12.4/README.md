# Same-directory V5 rename regression

The test invokes rename(2) directly. It does not use a command that
could fall back to copying and unlinking files. On a disposable native
V5 volume it exercises four directory formats: shortform, block,
Leaf1 and bounded DA_NODE. Each case tests:

- Rename a temporary regular file over an existing 4096-byte file.
  Verify that the source inode is preserved, the old name is absent,
  the destination holds the new 8192-byte content and exact used-inode
  accounting decreases by one.
- Rename a temporary file to a previously absent name. Verify inode
  identity, file contents and unchanged used-inode accounting.
- Rename over an existing empty file. Verify inode and contents.
- Read file contents again after a clean unmount and read-only remount.

The first replacement in the Leaf1 and DA_NODE cases has the destination
created before the filler files and the source after them, exercising
different data pages. Independently validate the unmounted image using
Linux xfs_db and xfs_repair -n.

The source-only patch is based on dev12.3 plus its RMAP directory fix.
The full archive includes both corrections. The formatter and repair
utilities are unchanged. Strict normal module cross-builds pass on both
FreeBSD 14.5 and 15.2. No native build is claimed for either release.

Large BMAP directory replacement, replacement across different parent
directories, replacing open/referenced targets, and file/directory
formats outside the supported profile remain limited. Targets with
allocations that cannot be retired completely in a single transaction
are rejected. Complete rsync execution and power-loss replay of these
new rename transactions were not tested.

See the result files for the exact observed runtime coverage.
