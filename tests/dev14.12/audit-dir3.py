#!/usr/bin/env python3
"""Read-only V5 directory BMAP/data and free-summary audit.

Only a regular disposable image is accepted. No metadata is modified.
The selected filenames are converted to numeric indices; the guest never
receives host paths or physical disk addresses.
"""
import argparse
import os
import re
import stat
import struct
import subprocess

BLOCK_SIZE = 4096
DA_ROOT = 8388608
FREE_ROOT = 16777216
FREE_CAPACITY = (BLOCK_SIZE - 64) // 2
BMAP_CAPACITY = (BLOCK_SIZE - 72) // 16
MIN_BMAP_RECORDS = BMAP_CAPACITY // 2
NULL_POINTER = (1 << 64) - 1


def u16(data, offset):
    return struct.unpack_from(">H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def u64(data, offset):
    return struct.unpack_from(">Q", data, offset)[0]


class Directory:
    """Independently decode V5 long-header BMAP and DIR3 data records."""

    def __init__(self, path, name):
        if not stat.S_ISREG(os.lstat(path).st_mode):
            raise ValueError("require a regular disposable image")
        self.image = open(path, "rb")
        sb = self.image.read(512)
        assert sb[:4] == b"XFSB" and u32(sb, 4) == BLOCK_SIZE
        self.ag_blocks = u32(sb, 84)
        self.ag_count = u32(sb, 88)
        self.inode_size = u16(sb, 104)
        self.inoplog = sb[123]
        self.aglog = sb[124]
        # V5 DIR3 carries a file type byte.
        self.ftype = True
        assert self.inode_size == 512
        result = subprocess.check_output(
            ["xfs_db", "-r", "-f", "-c", f"path {name}", "-c", "inode", path],
            text=True,
        )
        self.inode_number = int(re.search(r"current inode number is (\d+)", result)[1])
        disk = self.physical(self.inode_number >> self.inoplog)
        within = (self.inode_number & ((1 << self.inoplog) - 1)) * self.inode_size
        inode = self.block(disk)[within:within + self.inode_size]
        assert inode[:2] == b"IN" and inode[4] == 3 and u64(inode, 120) & 16
        self.size = u64(inode, 56)
        self.blocks = u64(inode, 64)
        self.records = u64(inode, 24)
        fork_length = (8 * inode[82] if inode[82] else self.inode_size - 176)
        fork = inode[176:176 + fork_length]
        self.extents = []
        self.leaves = []
        self.metadata_pages = set()
        self.level = 0
        if inode[5] == 2:
            self.extents = self.decode_records(fork, self.records)
        else:
            assert inode[5] == 3
            self.level = u16(fork, 0)
            cap = (fork_length - 4) // 16
            count = u16(fork, 2)
            assert 0 < count <= cap
            for slot in range(count):
                self.walk(u64(fork, 4 + 8 * (cap + slot)),
                          self.level - 1, u64(fork, 4 + 8 * slot))
        assert len(self.extents) == self.records
        assert all(a[0] + a[2] <= b[0] for a, b in zip(self.extents, self.extents[1:]))
        assert sum(extent[2] for extent in self.extents) + len(self.metadata_pages) == self.blocks
        for first, second in zip(self.leaves, self.leaves[1:]):
            assert first["right"] == second["pointer"]
            assert second["left"] == first["pointer"]
        if self.leaves:
            assert self.leaves[0]["left"] == NULL_POINTER
            assert self.leaves[-1]["right"] == NULL_POINTER
        self.data = {}
        self.summaries = {}
        self.indexes = {}
        for logical, disk, length in self.extents:
            for delta in range(length):
                block = logical + delta
                if block < DA_ROOT:
                    assert block < self.size // BLOCK_SIZE
                    self.data[block] = disk + delta
                elif block >= FREE_ROOT:
                    self.summaries[block - FREE_ROOT] = disk + delta
                else:
                    self.indexes[block] = disk + delta
        assert self.data and max(self.data) + 1 == self.size // BLOCK_SIZE
        self.check_bests()

    def check_bests(self):
        actual = {}
        for logical, disk in self.data.items():
            page = self.block(disk)
            if page[:4] == b"XDB3":
                assert logical == 0 and len(self.data) == 1 and not self.indexes
                return
            assert page[:4] == b"XDD3"
            best = u16(page, 50)
            assert best <= BLOCK_SIZE - 64
            assert not logical or best < BLOCK_SIZE - 64, f"empty mapped page {logical}"
            actual[logical] = best
        if self.summaries:
            covered = {}
            for group, disk in self.summaries.items():
                page = self.block(disk)
                assert page[:4] == b"XDF3"
                assert u32(page, 48) == group * FREE_CAPACITY
                valid, used = u32(page, 52), u32(page, 56)
                assert 0 < used <= valid <= FREE_CAPACITY
                counted = 0
                for slot in range(valid):
                    best = u16(page, 64 + 2 * slot)
                    if best != 0xffff:
                        covered[group * FREE_CAPACITY + slot] = best
                        counted += 1
                assert counted == used
            assert covered == actual
        else:
            assert DA_ROOT in self.indexes
            root = self.block(self.indexes[DA_ROOT])
            assert u16(root, 8) == 0x3df1
            pages = u32(root, BLOCK_SIZE - 4)
            assert pages == self.size // BLOCK_SIZE
            start = BLOCK_SIZE - 4 - 2 * pages
            covered = {db: u16(root, start + 2 * db) for db in range(pages)
                       if u16(root, start + 2 * db) != 0xffff}
            assert covered == actual

    def physical(self, encoded):
        group = encoded >> self.aglog
        relative = encoded & ((1 << self.aglog) - 1)
        assert group < self.ag_count and relative < self.ag_blocks
        return group * self.ag_blocks + relative

    def block(self, disk):
        self.image.seek(disk * BLOCK_SIZE)
        data = self.image.read(BLOCK_SIZE)
        assert len(data) == BLOCK_SIZE
        return data

    def decode_records(self, data, count):
        extents = []
        for slot in range(count):
            high, low = struct.unpack_from(">QQ", data, 16 * slot)
            assert not high >> 63
            logical = (high & ((1 << 63) - 1)) >> 9
            encoded = ((high & 511) << 43) | (low >> 21)
            length = low & 0x1fffff
            assert length > 0
            extents.append((logical, self.physical(encoded), length))
        return extents

    def walk(self, pointer, level, key):
        disk = self.physical(pointer)
        assert disk not in self.metadata_pages
        self.metadata_pages.add(disk)
        page = self.block(disk)
        assert page[:4] == b"BMA3" and u16(page, 4) == level
        count = u16(page, 6)
        assert 0 < count <= BMAP_CAPACITY
        if not level:
            extents = self.decode_records(page[72:], count)
            assert extents[0][0] == key
            self.extents.extend(extents)
            self.leaves.append(dict(pointer=pointer, count=count, key=key,
                                    left=u64(page, 8), right=u64(page, 16),
                                    extents=extents))
        else:
            assert u64(page, 72) == key
            for slot in range(count):
                self.walk(u64(page, 72 + 8 * (BMAP_CAPACITY + slot)),
                          level - 1, u64(page, 72 + 8 * slot))

    def report(self):
        print(f"DIR3_AUDIT inode={self.inode_number} depth={self.level} "
              f"records={self.records} metadata={len(self.metadata_pages)} "
              f"blocks={self.blocks} data={len(self.data)} "
              f"end={self.size // BLOCK_SIZE} summaries={sorted(self.summaries)}")
        for index, leaf in enumerate(self.leaves):
            print(f"leaf={index} ptr={leaf['pointer']} key={leaf['key']} "
                  f"records={leaf['count']} left={leaf['left']} right={leaf['right']}")
