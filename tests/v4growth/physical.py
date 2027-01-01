#!/usr/bin/env python3
"""Verify physical data beyond 16 TiB independently of FreeBSD's mapping."""
import os
import pathlib
import re
import stat
import subprocess
import sys

image = pathlib.Path(sys.argv[1])
last_ag = int(sys.argv[2])
record_count = int(sys.argv[3])
if not stat.S_ISREG(image.lstat().st_mode):
    raise SystemExit("Require a regular disposable image")
def xfs_db(*commands):
    arguments = ["xfs_db", "-r", "-f"]
    for command in commands:
        arguments += ["-c", command]
    return subprocess.check_output(arguments + [str(image)], text=True,
                                   env=dict(os.environ, LC_ALL="C"))

geometry_text = xfs_db("sb 0", "p agblocks agcount dblocks blocksize")
geometry = {key: int(value) for key, value in
            re.findall(r"^(\w+) = (\d+)$", geometry_text, re.M)}
assert geometry["agcount"] - 1 == last_ag
assert geometry["blocksize"] == 4096
listing = xfs_db(f"path /d{last_ag}/growth-bmap", "bmap")
extents = {}
for logical, ag, relative, length in re.findall(
        r"^data offset (\d+) startblock \d+ \((\d+)/(\d+)\) count (\d+) flag 0$",
        listing, re.M):
    assert int(length) == 1
    extents[int(logical)] = (int(ag), int(relative))
assert len(extents) == record_count + 1
first_high = (1 << 32) + 32
with image.open("rb") as raw:
    for logical, expected in [(0, b"FIRST"), (first_high, b"00000000"),
            (first_high + 2 * (record_count // 2),
             b"EDIT" + f"{record_count // 2:08d}"[4:].encode()),
            (first_high + 2 * (record_count - 1),
             f"{record_count - 1:08d}".encode() + b"E\0\0")]:
        ag, relative = extents[logical]
        physical_block = ag * geometry["agblocks"] + relative
        assert ag == last_ag and 2**32 < physical_block < geometry["dblocks"]
        raw.seek(physical_block * 4096)
        assert raw.read(len(expected)) == expected
        print(f"Logical block {logical}, AG {ag}, physical byte {physical_block*4096}, payload {expected!r}")
print(f"{len(extents)} extents mapped; selected payloads verified")
