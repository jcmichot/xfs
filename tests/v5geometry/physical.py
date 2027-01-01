"""Verify decoded XFS block addresses and actual file bytes.

Run only on detached disposable regular files after the guest exits.
Unlike the encoded startblock, the physical address uses sb_agblocks.
"""
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

image = Path(sys.argv[1])
mode = sys.argv[2]
assert mode in ("geometry", "fault", "deep")
if not stat.S_ISREG(image.lstat().st_mode):
    raise SystemExit("Expected a disposable regular image")


def db(*commands):
    arguments = ["xfs_db", "-r", "-f"]
    for command in commands:
        arguments.extend(["-c", command])
    return subprocess.check_output(arguments + [str(image)], text=True,
                                   env=dict(os.environ, LC_ALL="C"))


geometry = db("sb 0", "p dblocks agblocks agcount agblklog blocksize")
print(geometry, end="")
fields = {key: int(value) for key, value in
          re.findall(r"^(\w+) = (\d+)$", geometry, re.M)}
assert fields["blocksize"] == 4096
ag_count = fields["agcount"]
nominal_ag_blocks = fields["agblocks"]
assert nominal_ag_blocks != 1 << fields["agblklog"]
last_ag = ag_count - 1
high_logical_block = (1 << 32) + 32
original = bytes((index * 13 + 19) % 251 for index in range(4096))
record_count = 3500 if mode == "deep" else 600
targets = {"fault": {0: original, 2: b"HIGH\n"}} if mode == "fault" else {
    "fragment": {0: original, **{
        high_logical_block + 2 * index:
        (b"EDIT" + f"{index:08d}"[4:].encode() if index == 300
         else f"{index:08d}".encode()) +
        (b"END" if index in (599, record_count - 1) else b"")
        for index in range(record_count)}},
    "truncate": {0: original, 2: b"TE\0\0"},
}

with image.open("rb") as raw:
    for name, expected in targets.items():
        listing = db("path /last-ag/" + name, "p v3.inumber", "bmap")
        inode = int(re.search(r"^v3.inumber = (\d+)$", listing, re.M)[1])
        assert inode >> (fields["agblklog"] + 3) == last_ag
        mappings = re.findall(
            r"^data offset (\d+) startblock (\d+) \((\d+)/(\d+)\) "
            r"count (\d+) flag (\d+)$", listing, re.M)
        assert len(mappings) == len(expected), (name, len(mappings))
        checked = set()
        for logical, encoded, ag, relative, length, flag in mappings:
            logical, encoded, ag, relative, length, flag = map(
                int, (logical, encoded, ag, relative, length, flag))
            assert length == 1 and flag == 0
            assert ag == last_ag and logical in expected
            assert encoded == (ag << fields["agblklog"]) | relative
            physical_block = ag * nominal_ag_blocks + relative
            assert physical_block != encoded
            assert (1 << 32) < physical_block < fields["dblocks"]
            raw.seek(physical_block * 4096)
            payload = expected[logical]
            assert raw.read(len(payload)) == payload, (name, logical)
            checked.add(logical)
            if logical in (0, high_logical_block, high_logical_block + 1198, 2):
                print(f"{name}: inode {inode}, logical {logical}, "
                      f"encoded {encoded}, AG {ag}/{relative}, "
                      f"physical byte {physical_block * 4096}")
        assert checked == expected.keys()
        print(f"{name}: {len(checked)} physical payloads verified")
