<p align="center">
  <img src="docs/LogoXFS.webp" alt="XFS for FreeBSD" width="600">
</p>

# XFS for FreeBSD · alpha.0.1

> [!CAUTION]
> ## ALPHA SOFTWARE — DO NOT USE IN PRODUCTION
>
> **You may permanently lose every file on the disk. There is no guarantee that your data will survive.**
>
> This experimental kernel module can silently corrupt data, destroy filesystem metadata, make a volume unreadable by Linux or crash the host. A failed mount can leave changes on disk. Even a read-only mount cannot guarantee safety.
>
> **Use an isolated virtual machine with disposable images only.** Keep the original offline and maintain independent, verified backups. Never attach production disks or your only copy of any data to the test VM.
>
> This software is provided **AS IS**, without warranty of any kind, including any warranty of data integrity, recoverability or fitness for a particular purpose.

**Current version — alpha.0.1**

## Project

XFS for FreeBSD is an experimental native C implementation of XFS V5 for FreeBSD 14.5 and 15.2 on amd64. Its goal is to exchange filesystems with Linux while using FreeBSD VFS and GEOM directly. The kernel module `xfs.ko` handles filesystem operations. The separate `newfs_xfs` utility creates test volumes. Neither requires FUSE or a resident Linux service.

## Linux and FreeBSD support

The Linux column refers to XFS with the relevant kernel features and xfsprogs installed. **Yes** means the operation is implemented. **Partial** means only specific layouts or cases are supported. **No** means unavailable or outside the qualified scope of this alpha. No entry guarantees data integrity.

| Volume management | Linux | FreeBSD |
|---|:---:|:---:|
| Create an XFS V5 filesystem | Yes | Partial |
| Mount a clean V5 volume read-only | Yes | Yes |
| Mount read-write | Yes | Partial |
| Unmount | Yes | Yes |
| Use a partition or disk image | Yes | Yes |
| Use multiple allocation groups | Yes | Partial |
| Grow a mounted filesystem | Yes | No |
| Freeze and thaw | Yes | No |
| External log or realtime device | Yes | No |

| Files and directories | Linux | FreeBSD |
|---|:---:|:---:|
| Open, read and close a regular file | Yes | Yes |
| Read sparse or fragmented files | Yes | Yes |
| Create a regular file | Yes | Partial |
| Overwrite data | Yes | Partial |
| Append or extend | Yes | Partial |
| Truncate | Yes | Partial |
| Write sparse files | Yes | Partial |
| Synchronize file data with fsync | Yes | Partial |
| Delete files | Yes | Partial |
| Rename within a directory | Yes | Partial |
| Move files between directories | Yes | Partial |
| Look up long names | Yes | Yes |
| Enumerate directory entries | Yes | Yes |
| Read shortform, block, Leaf1, LeafN and node directories | Yes | Yes |
| Modify large indexed directories | Yes | Partial |
| Convert directory formats | Yes | Partial |
| Split and merge directory nodes | Yes | Partial |
| Reclaim directory data and free-space blocks | Yes | Partial |
| Clone files using reflink | Yes | No |
| Online file defragmentation | Yes | No |

| Allocation and metadata | Linux | FreeBSD |
|---|:---:|:---:|
| Verify metadata CRC32C and UUIDs | Yes | Yes |
| Read inline and BMAP extents | Yes | Yes |
| Allocate and release blocks | Yes | Partial |
| Allocate and release inodes | Yes | Partial |
| Update free-space trees (BNOBT, CNTBT) | Yes | Partial |
| Update inode trees (INOBT, FINOBT) | Yes | Partial |
| Update reverse mappings (RMAPBT) | Yes | Partial |
| Update reference counts (REFCNTBT) | Yes | Partial |
| Convert inline extents to BMAP trees | Yes | Partial |
| Split, merge and redistribute BMAP nodes | Yes | Partial |
| Handle shared extents and copy-on-write | Yes | Partial |
| Use bigtime and large extent counters | Yes | Partial |
| Read ownership, permissions and timestamps | Yes | Yes |
| Read and write extended attributes | Yes | Partial |
| Read POSIX ACLs | Yes | Partial |
| Fully enforce Linux ACLs and security labels | Yes | No |
| Enforce user, group and project quotas | Yes | No |

| Logging, recovery and administration | Linux | FreeBSD |
|---|:---:|:---:|
| Detect a dirty internal log | Yes | Yes |
| Journal metadata changes | Yes | Partial |
| Replay Linux log records | Yes | Partial |
| Reassemble transactions spanning records | Yes | Partial |
| Replay interleaved transactions | Yes | Partial |
| Resume interrupted whole-page metadata writes | Yes | Partial |
| Match completed EFI/EFD, RUI/RUD and BUI/BUD pairs | Yes | Partial |
| Execute outstanding deferred operations | Yes | No |
| Replay buffer cancellations | Yes | No |
| Recover reflink or quota transactions | Yes | No |
| Automatically replay arbitrary supported Linux workloads | Yes | No |
| Check and repair an offline filesystem with native tools | Yes | No |
| Scrub a mounted filesystem | Yes | No |

## Repository structure

| Directory | Description |
|---|---|
| `src/` | Kernel module, filesystem implementation and native utilities |
| `docs/` | Documentation and project artwork |
| `tools/` | Supplementary administration and recovery tools |

## Build and test

Use an isolated FreeBSD guest with matching kernel sources. Run the following commands from the repository root.

```sh
cd src
make clean
make
make newfs_xfs
kldload ./xfs.ko
```

For a first read-only check, use a **disposable copy** of a cleanly unmounted XFS V5 image. Use a new mount point and the device name returned by mdconfig.

```sh
set -e
mnt=$(mktemp -d /tmp/xfs-test.XXXXXX)
md=$(mdconfig -a -t vnode -o readonly -f /tmp/xfs-copy.img)
mount -t xfs -o ro "/dev/$md" "$mnt"
ls -la "$mnt"
umount "$mnt"
mdconfig -d -u "${md#md}"
rmdir "$mnt"
```

For write tests, attach a separate writable clone. In the following examples, /dev/vtbd1 must be the disposable clone. Choose one mount command.

```sh
# Clean volume
mount -t xfs -o rw /dev/vtbd1 /mnt

# Experimental Linux log replay on a separate dirty clone
mount -t xfs -o rw,recoverlinux /dev/vtbd1 /mnt
```

Ordinary mounts refuse dirty logs. Recovery can write metadata before mount returns. Unresolved intents require Linux recovery on a fresh copy. Never clear a log to force a mount.

After a successful test, unmount the clone and detach it before moving it to Linux. Run `xfs_repair -n` on the unmounted clone and compare file checksums with an independent reference. A clean metadata check cannot establish that file contents survived.

## Reporting problems

Include the FreeBSD release, architecture, Git commit, filesystem geometry, creation and mount options, reproduction steps and relevant kernel messages. Remove sensitive information. Never upload private disk images.

## References

- [FreeBSD Architecture Handbook](https://docs.freebsd.org/en/books/arch-handbook/)
- [Linux XFS documentation](https://docs.kernel.org/filesystems/xfs/index.html)
- [XFS administration tools](https://git.kernel.org/pub/scm/fs/xfs/xfsprogs-dev.git/)
