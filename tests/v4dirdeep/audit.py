#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Independent read-only DIR2 audit using xfs_db's physical BMAP coordinates.

Only accepts a regular, non-symlink image. Never opens a device. Tests
reciprocal DA siblings, parent high keys, stale counts and XD2F coverage.
The offline Linux xfs_repair remains the primary integrity check.
"""
import argparse
import bisect
import os
import re
import stat
import struct
import subprocess
from collections import defaultdict
from pathlib import Path

BLOCK = 4096
DA_ROOT = 1 << 23
FREE_ROOT = 2 * DA_ROOT
BESTS = (BLOCK - 16) // 2
NODE = 0xFEBE
LEAFN = 0xD2FF
FREE = 0x58443246
DATA = 0x58443244

parser = argparse.ArgumentParser()
parser.add_argument("image", type=Path)
parser.add_argument("directory")
args = parser.parse_args()
if not stat.S_ISREG(args.image.lstat().st_mode):
    parser.error("a disposable regular image is required")
if not re.fullmatch(r"/d[0-9]+", args.directory):
    parser.error("expected a laboratory directory /dN")


def db(*commands):
    arguments = ["xfs_db", "-r", "-f"]
    for command in commands:
        arguments.extend(("-c", command))
    return subprocess.check_output(arguments + [str(args.image)], text=True,
                                   env=dict(os.environ, LC_ALL="C"))


superblock = db("sb 0", "p dblocks agblocks blocksize")
fields = {key: int(value) for key, value in re.findall(r"^(\w+) = (\d+)$", superblock, re.M)}
assert fields["blocksize"] == BLOCK
mapping = db(f"path {args.directory}", "p core.size core.nblocks core.nextents", "bmap")
size = int(re.search(r"^core.size = (\d+)$", mapping, re.M)[1])
assert size % BLOCK == 0
ranges = []
for match in re.finditer(r"data offset (\d+) startblock \d+ \((\d+)/(\d+)\) count (\d+) flag (\d+)", mapping):
    logical, ag, relative, count, flag = map(int, match.groups())
    physical = ag * fields["agblocks"] + relative
    assert not flag and count and physical + count <= fields["dblocks"]
    assert not ranges or ranges[-1][0] + ranges[-1][2] <= logical
    ranges.append((logical, physical, count))
assert len(ranges) == int(re.search(r"^core.nextents = (\d+)$", mapping, re.M)[1])
starts = [extent[0] for extent in ranges]
fd = os.open(args.image, os.O_RDONLY | os.O_NOFOLLOW)


def physical_page(logical):
    index = bisect.bisect_right(starts, logical) - 1
    if index < 0:
        return None
    start, physical, count = ranges[index]
    return physical + logical - start if logical - start < count else None


def page(logical):
    physical = physical_page(logical)
    assert physical is not None, f"unmapped page {logical}"
    result = os.pread(fd, BLOCK, physical * BLOCK)
    assert len(result) == BLOCK
    return result


def u16(data, offset):
    return struct.unpack_from(">H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


visited = set()
levels = defaultdict(list)
leaf_records = 0
live_records = 0


def visit(logical, level):
    global leaf_records, live_records
    assert DA_ROOT <= logical < FREE_ROOT and logical not in visited
    visited.add(logical)
    data = page(logical)
    count = u16(data, 12)
    assert 0 < count <= (BLOCK - 16) // 8
    assert u16(data, 8) == (NODE if level else LEAFN)
    assert not level or level == u16(data, 14)
    records = [struct.unpack_from(">II", data, 16 + 8 * slot) for slot in range(count)]
    assert all(records[index - 1][0] <= records[index][0] for index in range(1, count))
    levels[level].append((logical, u32(data, 4), u32(data, 0), count))
    if level:
        for high, child in records:
            assert child > DA_ROOT and visit(child, level - 1) == high
    else:
        leaf_records += count
        active = 0
        for _, address in records:
            if address:
                assert address * 8 < size and physical_page(address * 8 // BLOCK) is not None
                active += 1
        assert count - active == u16(data, 14)
        live_records += active
    return records[-1][0]


root_level = u16(page(DA_ROOT), 14)
visit(DA_ROOT, root_level)
if root_level == 1:
    root_page = page(DA_ROOT)
    lower = 0
    for slot in range(u16(root_page, 12)):
        upper, child = struct.unpack_from(">II", root_page, 16 + 8 * slot)
        if u16(page(child), 12) == (BLOCK - 16) // 8:
            print(f"FULL_LEAF logical {child} hash_range ({lower},{upper}]")
        lower = upper

for level, nodes in sorted(levels.items()):
    for index, (logical, backward, forward, count) in enumerate(nodes):
        assert backward == (nodes[index - 1][0] if index else 0)
        assert forward == (nodes[index + 1][0] if index + 1 < len(nodes) else 0)
    print(f"DA_LEVEL {level} pages {len(nodes)} max_records {max(entry[3] for entry in nodes)}")
# Every mapped index page must be reachable.
assert sum(count for logical, _, count in ranges if DA_ROOT <= logical < FREE_ROOT) == len(visited)
summary_pages = 0
used_pages = 0
for logical, _, length in ranges:
    if logical < FREE_ROOT:
        continue
    for summary_block in range(logical, logical + length):
        summary = page(summary_block)
        first = (summary_block - FREE_ROOT) * BESTS
        assert u32(summary, 0) == FREE and u32(summary, 4) == first
        valid, used = u32(summary, 8), u32(summary, 12)
        assert valid <= BESTS and first + valid <= size // BLOCK
        actual = 0
        for slot in range(valid):
            value = u16(summary, 16 + 2 * slot)
            if value == 0xFFFF:
                assert physical_page(first + slot) is None
            else:
                data = page(first + slot)
                assert u32(data, 0) == DATA and u16(data, 6) == value
                actual += 1
        assert actual == used
        summary_pages += 1
        used_pages += actual
assert used_pages == sum(count for logical, _, count in ranges if logical < DA_ROOT)
os.close(fd)
print(f"BMAP_EXTENTS {len(ranges)} DATA_PAGES {used_pages} XD2F_PAGES {summary_pages}")
print(f"LEAF_RECORDS {leaf_records} LIVE_RECORDS {live_records} FILE_NAMES {live_records - 2}")
print(f"ROOT_LEVEL {root_level} AUDIT_PASS")
