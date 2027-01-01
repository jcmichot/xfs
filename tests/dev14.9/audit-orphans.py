#!/usr/bin/env python3
"""Read only the AGI unlinked heads from a regular disposable image."""
import os
import stat
import struct
import sys

path, expectation = sys.argv[1:]
if not stat.S_ISREG(os.lstat(path).st_mode):
    raise SystemExit("Expected a regular disposable image, not a device")
with open(path, "rb") as image:
    superblock = image.read(512)
    assert superblock[:4] == b"XFSB"
    block_size = struct.unpack_from(">I", superblock, 4)[0]
    ag_size, ag_count = struct.unpack_from(">II", superblock, 84)
    sector_size = struct.unpack_from(">H", superblock, 102)[0]
    heads = []
    for ag_index in range(ag_count):
        image.seek(ag_index * ag_size * block_size + 2 * sector_size)
        header = image.read(sector_size)
        assert header[:4] == b"XAGI"
        assert struct.unpack_from(">I", header, 8)[0] == ag_index
        for bucket, inode in enumerate(struct.unpack_from(">64I", header, 40)):
            if inode != 0xffffffff:
                heads.append((ag_index, bucket, inode))
    print(f"AGI: checked {ag_count} allocation groups; nonempty heads={len(heads)}")
    for ag_index, bucket, inode in heads:
        print(f"AG={ag_index} bucket={bucket} relative_inode={inode}")
    assert expectation in ("empty", "dirty")
    assert bool(heads) == (expectation == "dirty")
