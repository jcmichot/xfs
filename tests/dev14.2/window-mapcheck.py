"""Check actual physical addressing, without trusting encoded startblock.

Only offline regular disposable images are accepted.
"""
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

image = Path(sys.argv[1])
expected_ag = int(sys.argv[2])
if not stat.S_ISREG(image.lstat().st_mode):
    raise SystemExit("Expected a regular fixture file")

def db(*commands):
    args = ["xfs_db", "-r", "-f"]
    for command in commands:
        args.extend(["-c", command])
    return subprocess.check_output(args + [str(image)], text=True,
                                   env=dict(os.environ, LC_ALL="C"))

geometry = db("sb", "p dblocks agblocks agcount blocksize")
print(geometry, end="")
fields = {key: int(value) for key, value in
          re.findall(r"^(\w+) = (\d+)$", geometry, re.M)}
assert fields["blocksize"] == 4096
assert expected_ag == fields["agcount"] - 1
mapping = db(f"path /d{expected_ag}/window-new", "bmap")
print(mapping, end="")
record = re.search(r"data offset 4294967296 startblock \d+ \((\d+)/(\d+)\)", mapping)
assert record is not None
group, relative = map(int, record.groups())
assert group == expected_ag and relative < fields["agblocks"]
physical = (group * fields["agblocks"] + relative) * 4096
assert physical > 2**44 and physical < fields["dblocks"] * 4096
with image.open("rb") as raw:
    raw.seek(physical + 29)
    assert raw.read(8) == b"\0\0\0\0HIGH"
print(f"PHYSICAL_PASS byte={physical + 33} AG={group}")
