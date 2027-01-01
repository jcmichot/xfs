#!/usr/bin/env python3
"""Wrap a disposable raw XFS image in a fresh GPT disk image.

The input must be an ordinary file and the output must not exist.  No
device nodes are opened, and no existing files are modified.
"""
import argparse
import os
import pathlib
import stat
import struct
import uuid
import zlib

SECTOR = 512
FIRST = 2048
ENTRIES = 128
ENTRY_SIZE = 128
TABLE_SECTORS = ENTRIES * ENTRY_SIZE // SECTOR


def gpt_header(current, alternate, first, last, disk_guid, table_lba, crc):
    fields = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92,
                         0, 0, current, alternate, first, last,
                         disk_guid.bytes_le, table_lba, ENTRIES,
                         ENTRY_SIZE, crc)
    header = bytearray(fields.ljust(SECTOR, b"\0"))
    struct.pack_into("<I", header, 16, zlib.crc32(header[:92]))
    return header


def wrap(source, dest):
    if not stat.S_ISREG(source.lstat().st_mode):
        raise ValueError("input must be regular image")
    with source.open("rb", buffering=0) as src:
        size = os.fstat(src.fileno()).st_size
        if not size or size % SECTOR:
            raise ValueError("unaligned image size")
        last = FIRST + size // SECTOR - 1
        final = last + TABLE_SECTORS + 1
        table = bytearray(ENTRIES * ENTRY_SIZE)
        type_guid = uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4")
        entry = struct.pack("<16s16sQQQ72s", type_guid.bytes_le,
                            uuid.uuid4().bytes_le, FIRST, last, 0,
                            "xfsgeom".encode("utf-16le").ljust(72, b"\0"))
        table[:ENTRY_SIZE] = entry
        crc = zlib.crc32(table)
        disk_guid = uuid.uuid4()
        mbr = bytearray(SECTOR)
        mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\0\x02\0",
                                  0xee, b"\xff\xff\xff", 1,
                                  min(final, 0xffffffff))
        mbr[510:512] = b"\x55\xaa"
        with dest.open("xb", buffering=0) as out:
            out.truncate((final + 1) * SECTOR)
            out.write(mbr)
            out.write(gpt_header(1, final, FIRST, last, disk_guid, 2, crc))
            out.write(table)
            out.seek((final - TABLE_SECTORS) * SECTOR)
            out.write(table)
            out.write(gpt_header(final, 1, FIRST, last, disk_guid,
                                 final - TABLE_SECTORS, crc))
            pos = 0
            while pos < size:
                data = src.read(1024 * 1024)
                if not data:
                    raise IOError("short source read")
                if any(data):
                    out.seek(FIRST * SECTOR + pos)
                    out.write(data)
                pos += len(data)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    args = parser.parse_args()
    wrap(args.source, args.output)
