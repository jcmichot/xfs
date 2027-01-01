#!/usr/bin/env python3
"""Read-only V4 directory BMAP/data audit and deterministic cut selection.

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
FREE_CAPACITY = (BLOCK_SIZE - 16) // 2
BMAP_CAPACITY = (BLOCK_SIZE - 24) // 16
MIN_BMAP_RECORDS = BMAP_CAPACITY // 2
NULL_POINTER = (1 << 64) - 1


def u16(data, offset):
    return struct.unpack_from(">H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def u64(data, offset):
    return struct.unpack_from(">Q", data, offset)[0]


class Directory:
    """Independently decode V4 long-header BMAP and DIR2 data records."""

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
        # Feature bit: V4 ftype appears in features2.
        self.ftype = bool(u32(sb, 200) & 0x200)
        result = subprocess.check_output(
            ["xfs_db", "-r", "-f", "-c", f"path {name}", "-c", "inode", path],
            text=True,
        )
        self.inode_number = int(re.search(r"current inode number is (\d+)", result)[1])
        disk = self.physical(self.inode_number >> self.inoplog)
        within = (self.inode_number & ((1 << self.inoplog) - 1)) * self.inode_size
        inode = self.block(disk)[within:within + self.inode_size]
        assert inode[:2] == b"IN" and inode[4] == 2
        self.size = u64(inode, 56)
        self.blocks = u64(inode, 64)
        self.records = u32(inode, 76)
        fork_length = (8 * inode[82] if inode[82] else self.inode_size - 100)
        fork = inode[100:100 + fork_length]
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
            if page[:4] == b"XD2B":
                assert logical == 0 and len(self.data) == 1 and not self.indexes
                return
            assert page[:4] == b"XD2D"
            best = u16(page, 6)
            assert best <= BLOCK_SIZE - 16
            assert not logical or best < BLOCK_SIZE - 16, f"empty mapped page {logical}"
            actual[logical] = best
        if self.summaries:
            covered = {}
            for group, disk in self.summaries.items():
                page = self.block(disk)
                assert page[:4] == b"XD2F"
                assert u32(page, 4) == group * FREE_CAPACITY
                valid, used = u32(page, 8), u32(page, 12)
                assert 0 < used <= valid <= FREE_CAPACITY
                counted = 0
                for slot in range(valid):
                    best = u16(page, 16 + 2 * slot)
                    if best != 0xffff:
                        covered[group * FREE_CAPACITY + slot] = best
                        counted += 1
                assert counted == used
            assert covered == actual
        else:
            assert DA_ROOT in self.indexes
            root = self.block(self.indexes[DA_ROOT])
            assert u16(root, 8) == 0xd2f1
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
        assert page[:4] == b"BMAP" and u16(page, 4) == level
        count = u16(page, 6)
        assert 0 < count <= BMAP_CAPACITY
        if not level:
            extents = self.decode_records(page[24:], count)
            assert extents[0][0] == key
            self.extents.extend(extents)
            self.leaves.append(dict(pointer=pointer, count=count, key=key,
                                    left=u64(page, 8), right=u64(page, 16),
                                    extents=extents))
        else:
            assert u64(page, 24) == key
            for slot in range(count):
                self.walk(u64(page, 24 + 8 * (BMAP_CAPACITY + slot)),
                          level - 1, u64(page, 24 + 8 * slot))

    def names(self, logical):
        page = self.block(self.data[logical])
        assert page[:4] == b"XD2D" and logical > 0
        indices = []
        offset = 16
        while offset < BLOCK_SIZE:
            if u16(page, offset) == 0xffff:
                length = u16(page, offset + 2)
            else:
                name_length = page[offset + 8]
                name = page[offset + 9:offset + 9 + name_length].decode("ascii")
                match = re.fullmatch(r"deep-(\d{5})-[a-z]+", name)
                assert match is not None
                indices.append(int(match[1]))
                length = (11 + self.ftype + name_length + 7) & ~7
            assert length >= 8 and offset + length <= BLOCK_SIZE
            assert u16(page, offset + length - 2) == offset
            offset += length
        assert offset == BLOCK_SIZE and indices
        return indices

    def report(self):
        print(f"DIR2_AUDIT inode={self.inode_number} depth={self.level} "
              f"records={self.records} metadata={len(self.metadata_pages)} "
              f"blocks={self.blocks} data={len(self.data)} "
              f"end={self.size // BLOCK_SIZE} summaries={sorted(self.summaries)}")
        for index, leaf in enumerate(self.leaves):
            print(f"leaf={index} ptr={leaf['pointer']} key={leaf['key']} "
                  f"records={leaf['count']} left={leaf['left']} right={leaf['right']}")

    def select(self, mode):
        if mode == "tail":
            group = max(self.data) // FREE_CAPACITY
            pages = [page for page in self.data if page // FREE_CAPACITY == group]
            assert group and group in self.summaries and 0 < len(pages) <= 8
        elif mode == "first-merge":
            assert len(self.leaves) >= 2
            first, second = self.leaves[:2]
            required = first["count"] + second["count"] - BMAP_CAPACITY + 1
            pages = [logical for leaf in (first, second)
                     for logical, _, length in leaf["extents"]
                     if 0 < logical < DA_ROOT and length == 1][:required]
            assert required > 0 and len(pages) == required
            print(f"selection={mode} required_records={required}")
        else:
            assert self.level > 0 and len(self.leaves) >= 2
            candidates = []
            for index, leaf in enumerate(self.leaves):
                if (mode == "first" and index != 0) or (mode == "last" and
                        index != len(self.leaves) - 1) or (mode == "interior" and
                        not 0 < index < len(self.leaves) - 1):
                    continue
                required = max(1, leaf["count"] - MIN_BMAP_RECORDS + 1)
                pages = [logical for logical, _, length in leaf["extents"]
                         if 0 < logical < DA_ROOT and length == 1]
                if len(pages) >= required:
                    candidates.append((required, index, pages[:required]))
            if not candidates:
                raise ValueError("no sufficiently fragmented selected BMAP leaf")
            required, index, pages = min(candidates)
            print(f"selection={mode} leaf={index} required_records={required} pages={pages}")
        indices = [index for page in pages for index in self.names(page)]
        assert len(set(indices)) == len(indices)
        print(f"selected_data_pages={len(pages)} selected_names={len(indices)}")
        return sorted(indices)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image")
    parser.add_argument("--path", default="/deep")
    parser.add_argument("--select", choices=("tail", "first", "interior", "last", "first-merge"))
    parser.add_argument("--targets")
    args = parser.parse_args()
    directory = Directory(args.image, args.path)
    directory.report()
    if args.select:
        assert args.targets
        with open(args.targets, "x", encoding="ascii") as output:
            for index in directory.select(args.select):
                print(index, file=output)


if __name__ == "__main__":
    main()
