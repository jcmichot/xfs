#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Independent read-only scan of XFS V5 AG-owned reverse map records.

The full on-disk validator is Debian's xfs_repair -n. This focused
regression walks the sibling sequence in tree order, including across
parent boundaries; no mutation, mounting or device access is attempted.
Only disposable regular files with 4 KiB blocks and 512-byte sectors
(the profile supported by these regressions) are accepted.
"""
import argparse
import os
import stat
import struct

BLOCK_SIZE = 4096
RECORD_SIZE = 24
HEADER_SIZE = 56
FANOUT = (BLOCK_SIZE - HEADER_SIZE) // 44
LEAF_CAPACITY = (BLOCK_SIZE - HEADER_SIZE) // RECORD_SIZE
AG_OWNER = (1 << 64) - 5
NO_SIBLING = (1 << 32) - 1


def u16(data, offset):
    return struct.unpack_from(">H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def u64(data, offset):
    return struct.unpack_from(">Q", data, offset)[0]


def read_at(fd, offset, size):
    data = os.pread(fd, size, offset)
    if len(data) != size:
        raise ValueError(f"short read at byte {offset}")
    return data


def scan_group(fd, ag_number, group_blocks, group_stride):
    group_start = ag_number * group_stride
    agf = read_at(fd, group_start * BLOCK_SIZE + 512, 512)
    if (agf[:4] != b"XAGF" or u32(agf, 8) != ag_number
            or u32(agf, 12) != group_blocks):
        raise ValueError(f"AG{ag_number}: invalid AGF")
    root, height, expected_blocks = u32(agf, 24), u32(agf, 36), u32(agf, 80)
    if not 1 <= height <= 16 or not 1 <= expected_blocks <= group_blocks:
        raise ValueError(f"AG{ag_number}: unsupported RMAP geometry")
    visited = set()
    leaves = []

    def walk(block, level):
        if not 0 < block < group_blocks or block in visited:
            raise ValueError(f"AG{ag_number}: invalid/repeated RMAP block {block}")
        visited.add(block)
        disk_block = group_start + block
        page = read_at(fd, disk_block * BLOCK_SIZE, BLOCK_SIZE)
        count = u16(page, 6)
        capacity = FANOUT if level else LEAF_CAPACITY
        if (page[:4] != b"RMB3" or u16(page, 4) != level
                or not 1 <= count <= capacity
                or u64(page, 16) != disk_block * 8
                or u32(page, 48) != ag_number):
            raise ValueError(f"AG{ag_number}: invalid RMAP page {block}")
        if level:
            pointer_offset = HEADER_SIZE + FANOUT * 40
            for index in range(count):
                walk(u32(page, pointer_offset + 4 * index), level - 1)
        else:
            records = [struct.unpack_from(">IIQQ", page,
                        HEADER_SIZE + RECORD_SIZE * index)
                       for index in range(count)]
            leaves.append((block, u32(page, 8), u32(page, 12), records))

    walk(root, height - 1)
    if len(visited) != expected_blocks:
        raise ValueError(f"AG{ag_number}: expected {expected_blocks} RMAP blocks, "
                         f"visited {len(visited)}")
    previous = None
    previous_leaf = None
    merged_candidates = 0
    boundary_candidates = 0
    record_count = 0
    owner_count = 0
    for index, (block, left, right, records) in enumerate(leaves):
        expected_left = leaves[index - 1][0] if index else NO_SIBLING
        expected_right = leaves[index + 1][0] if index + 1 < len(leaves) else NO_SIBLING
        if left != expected_left or right != expected_right:
            raise ValueError(f"AG{ag_number}: bad leaf sibling links at {block}")
        for record in records:
            start, length, owner, offset = record
            if not length or start + length > group_blocks:
                raise ValueError(f"AG{ag_number}: invalid range {record}")
            record_count += 1
            if owner == AG_OWNER:
                owner_count += 1
                if offset:
                    raise ValueError(f"AG{ag_number}: AG owner has nonzero offset")
            if previous is not None:
                if start < previous[0]:
                    raise ValueError(f"AG{ag_number}: decreasing physical keys")
                if (previous[2] == owner == AG_OWNER and previous[3] == offset == 0
                        and previous[0] + previous[1] == start):
                    merged_candidates += 1
                    boundary_candidates += previous_leaf != block
                    print(f"NONCANONICAL AG{ag_number} leaf {previous_leaf}->{block} "
                          f"records {previous[:2]} and {record[:2]}")
            previous, previous_leaf = record, block
    print(f"AG{ag_number}: root={root} height={height} "
          f"leaves={len(leaves)} records={record_count} AGowners={owner_count} "
          f"mergeable={merged_candidates} cross_leaf={boundary_candidates}")
    return merged_candidates


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", help="disposable regular image file")
    args = parser.parse_args()
    fd = os.open(args.image, os.O_RDONLY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode):
            raise ValueError("refusing non-regular input")
        sb = read_at(fd, 0, BLOCK_SIZE)
        data_blocks, group_stride, groups = u64(sb, 8), u32(sb, 84), u32(sb, 88)
        if (sb[:4] != b"XFSB" or u32(sb, 4) != BLOCK_SIZE or
                (u16(sb, 100) & 15) != 5 or u16(sb, 102) != 512 or
                not group_stride or not groups or
                info.st_size < data_blocks * BLOCK_SIZE or
                not (groups - 1) * group_stride < data_blocks <= groups * group_stride):
            raise ValueError("unsupported XFS V5 test geometry")
        candidates = sum(scan_group(fd, group,
                         min(group_stride, data_blocks - group * group_stride),
                         group_stride) for group in range(groups))
        if candidates:
            raise ValueError(f"{candidates} adjacent AG owner pairs need coalescing")
        print("RMAP_AG_AUDIT_PASS")
    finally:
        os.close(fd)


if __name__ == "__main__":
    main()
