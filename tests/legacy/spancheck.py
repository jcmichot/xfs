"""Verify every byte of the cross-AG test using physical block offsets."""
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

image = Path(sys.argv[1])
if not stat.S_ISREG(image.lstat().st_mode):
    raise SystemExit("Expected a regular fixture file")
out = subprocess.check_output(
    ['xfs_db', '-r', '-f', '-c', 'sb', '-c', 'p agblocks blocksize',
     '-c', 'path /span', '-c', 'bmap', str(image)],
    env=dict(os.environ, LC_ALL='C'), text=True)
print(out, end='')
agblocks = int(re.search(r'agblocks = (\d+)', out)[1])
assert 'blocksize = 4096' in out
groups = set()
offset = 0
with image.open('rb') as raw:
    for m in re.finditer(r'data offset (\d+) startblock \d+ \((\d+)/(\d+)\) count (\d+) flag 0', out):
        logical, ag, start, count = map(int, m.groups())
        assert logical == offset and start + count <= agblocks
        groups.add(ag)
        raw.seek((ag * agblocks + start) * 4096)
        for block in range(logical, logical + count):
            assert raw.read(4096) == bytes([110 + block // 256]) * 4096
        offset += count
assert len(groups) >= 2 and offset == 105 * 256
print("105 MiB verified across", len(groups), "AGs")
