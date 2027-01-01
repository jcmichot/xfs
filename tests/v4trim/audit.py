#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Independent read-only V4 BMAP structural audit on a disposable image."""
import argparse
import os
import re
import stat
import struct
import subprocess
from collections import defaultdict
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('image', type=Path)
parser.add_argument('pathname')
args = parser.parse_args()
if not stat.S_ISREG(args.image.lstat().st_mode):
    parser.error('regular non-symlink image required')
if not re.fullmatch(r'/d[0-9]+/(fragment|preallocate)', args.pathname):
    parser.error('expected a laboratory pathname')


def db(*commands):
    command = ['xfs_db', '-r', '-f']
    for item in commands:
        command.extend(('-c', item))
    return subprocess.check_output(command + [str(args.image)], text=True,
                                   env=dict(os.environ, LC_ALL='C'))


fields = db('sb 0', 'p blocksize agblocks agcount dblocks agblklog inopblog inodesize logstart logblocks')
superblock = {key: int(value) for key, value in re.findall(r'^(\w+) = (\d+)$', fields, re.M)}
blocksize = superblock['blocksize']
assert blocksize == 4096
capacity = (blocksize - 24) // 16
allocation_group_log = superblock['agblklog']
inodes_per_block_log = superblock['inopblog']
ag_blocks = superblock['agblocks']
fs_blocks = superblock['dblocks']
inode_size = superblock['inodesize']
null = (1 << 64) - 1
fd = os.open(args.image, os.O_RDONLY | os.O_NOFOLLOW)


def physical(encoded, count=1):
    group, relative = divmod(encoded, 1 << allocation_group_log)
    linear = group * ag_blocks + relative
    assert group < superblock['agcount'] and count and relative >= 4
    assert relative + count <= ag_blocks and linear + count <= fs_blocks
    return linear


def u16(data, offset):
    return struct.unpack_from('>H', data, offset)[0]


def u32(data, offset):
    return struct.unpack_from('>I', data, offset)[0]


def u64(data, offset):
    return struct.unpack_from('>Q', data, offset)[0]


inode_report = db(f'path {args.pathname}', 'inode')
inode_number = int(re.search(r'current inode number is (\d+)', inode_report)[1])
inode_block = physical(inode_number >> inodes_per_block_log)
inode_slot = inode_number & ((1 << inodes_per_block_log) - 1)
inode = os.pread(fd, inode_size, inode_block * blocksize + inode_slot * inode_size)
assert u16(inode, 0) == 0x494e and inode[4] == 2
file_size, file_blocks, file_records = u64(inode, 56), u64(inode, 64), u32(inode, 76)
fork_length = inode[82] * 8 if inode[82] else inode_size - 100
fork = inode[100:100+fork_length]
levels = defaultdict(list)
visited = set()
extents = []


def decode(records, count):
    for index in range(count):
        first, second = struct.unpack_from('>QQ', records, 16 * index)
        logical = (first & ((1 << 63) - 1)) >> 9
        unwritten = first >> 63
        encoded = ((first & 511) << 43) | (second >> 21)
        length = second & ((1 << 21) - 1)
        disk = physical(encoded, length)
        assert not extents or logical >= extents[-1][0] + extents[-1][2]
        if not unwritten:
            assert logical + length <= (file_size + blocksize - 1) // blocksize
        extents.append((logical, disk, length, unwritten))


def visit(pointer, level, low, high):
    disk = physical(pointer)
    assert disk not in visited and disk != inode_block
    visited.add(disk)
    page = os.pread(fd, blocksize, disk * blocksize)
    assert u32(page, 0) == 0x424d4150 and u16(page, 4) == level
    count = u16(page, 6)
    assert 0 < count <= capacity
    levels[level].append((pointer, u64(page, 8), u64(page, 16), count))
    if not level:
        before = len(extents)
        decode(page[24:], count)
        assert extents[before][0] == low and extents[-1][0] + extents[-1][2] <= high
        return
    keys = [u64(page, 24 + 8 * index) for index in range(count)]
    assert keys[0] == low and keys[-1] < high and all(a < b for a,b in zip(keys, keys[1:]))
    for index, key in enumerate(keys):
        child = u64(page, 24 + 8 * (capacity + index))
        visit(child, level - 1, key, keys[index+1] if index+1 < count else high)


if inode[5] == 2:
    assert file_records <= fork_length // 16
    decode(fork, file_records)
    depth = 0
elif inode[5] == 3:
    depth, count = u16(fork, 0), u16(fork, 2)
    root_capacity = (fork_length - 4) // 16
    assert 0 < depth <= 9 and 0 < count <= root_capacity
    keys = [u64(fork, 4 + 8 * index) for index in range(count)]
    assert all(a < b for a,b in zip(keys, keys[1:]))
    for index, key in enumerate(keys):
        visit(u64(fork, 4 + 8 * (root_capacity + index)), depth-1,
              key, keys[index+1] if index+1 < count else null)
    print(f'ROOT_CHILDREN {count}')
else:
    raise AssertionError('unexpected data fork format')

for level, pages in sorted(levels.items()):
    for index, (pointer, left, right, count) in enumerate(pages):
        assert left == (pages[index-1][0] if index else null)
        assert right == (pages[index+1][0] if index+1 < len(pages) else null)
        # A sole external page is permitted to be smaller than half full.
        assert len(pages) == 1 or count >= capacity // 2, (level, pointer, count)
    print(f'LEVEL {level} PAGES {len(pages)} MIN {min(page[3] for page in pages)} MAX {max(page[3] for page in pages)}')
assert len(extents) == file_records
assert sum(extent[2] for extent in extents) + len(visited) == file_blocks
# No block can belong to two data extents, a BMAP node, its own inode, or the log.
physical_ranges = sorted([(disk, disk+length) for _, disk, length, _ in extents] +
                         [(disk, disk+1) for disk in visited | {inode_block}])
for first, second in zip(physical_ranges, physical_ranges[1:]):
    assert first[1] <= second[0]
log_start = physical(superblock['logstart'], superblock['logblocks'])
assert all(end <= log_start or start >= log_start + superblock['logblocks'] for start,end in physical_ranges)
if extents:
    last = extents[-1]
    print(f'LAST_AG {last[1] // ag_blocks} LAST_PHYSICAL_BYTES {last[1] * blocksize}')
print(f'INODE {inode_number} SIZE {file_size} RECORDS {file_records} DATA_BLOCKS {sum(extent[2] for extent in extents)} METADATA_BLOCKS {len(visited)} UNWRITTEN_RECORDS {sum(extent[3] for extent in extents)} ROOT_LEVEL {depth} AUDIT_PASS')
os.close(fd)
