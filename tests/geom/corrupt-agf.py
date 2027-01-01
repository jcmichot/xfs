#!/usr/bin/env python3
"""Inject a single AGF version fault in a newly-created disposable image."""
import argparse
import pathlib
import re
import stat
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("image", type=pathlib.Path)
parser.add_argument("--last-ag", action="store_true")
args = parser.parse_args()
p = args.image
if not stat.S_ISREG(p.lstat().st_mode):
    raise SystemExit("refusing non-regular input")
fields = subprocess.check_output(
    ["xfs_db", "-r", "-f", "-c", "sb 0", "-c",
     "p agblocks agcount blocksize sectsize", str(p)], text=True)
geometry = {k: int(v) for k, v in
            re.findall(r"^(\w+) = (\d+)$", fields, re.M)}
ag = geometry["agcount"] - 1 if args.last_ag else 1
assert 0 < ag < geometry["agcount"]
offset = (ag * geometry["agblocks"] * geometry["blocksize"]
          + geometry["sectsize"])
assert offset + 8 < p.stat().st_size
with p.open("r+b", buffering=0) as f:
    f.seek(offset)
    assert f.read(8) == b"XAGF\0\0\0\1", "expected valid AGF magic/version"
    f.seek(offset + 4)
    f.write(bytes(4))
print(f"AG {ag}: AGF version zeroed at physical byte {offset + 4}")
