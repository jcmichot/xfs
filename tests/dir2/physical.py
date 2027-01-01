"""Verify high physical offsets using decoded xfs_db AG coordinates.

Only accepts offline, regular disposable images. The encoded XFS startblock
may differ from the physical block number on non-power-of-two AG layouts.
"""
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

image = Path(sys.argv[1])
if not stat.S_ISREG(image.lstat().st_mode):
    raise SystemExit("Expected a regular fixture file")

def db(*commands):
    args = ["xfs_db", "-r", "-f"]
    for command in commands:
        args.extend(["-c", command])
    return subprocess.check_output(args + [str(image)], text=True,
                                   env=dict(os.environ, LC_ALL='C'))

fields = db("sb", "p dblocks agblocks agcount blocksize inodesize versionnum")
print(fields, end='')
info = {key: int(value, 0) for key, value in
        re.findall(r'^(\w+) = (\w+)$', fields, re.M)}
count = info['agcount']
assert info['blocksize'] == 4096
assert count == (info['dblocks'] + info['agblocks'] - 1) // info['agblocks']
assert info['versionnum'] & 15 == 4
last = count - 1
assert last in (18, 31)
parent = f'path /d{last}'
index = db(f'agi {last}', 'p count freecount', parent,
           'p core.format core.size core.nextents', 'dblock 8388608', 'p')
print(index, end='')
assert 'core.format = 3 (btree)' in index and 'nhdr.info.magic = 0xfebe' in index
assert 'nhdr.level = 1' in index
assert int(re.search(r'nhdr.count = (\d+)', index)[1]) >= 3
assert 'count = 1088\nfreecount = 36\n' in index
summary = db(parent, 'dblock 16777216', 'p')
print(summary, end='')
assert 'fhdr.magic = 0x58443246' in summary
pages = int(re.search(r'core.size = (\d+)', index)[1]) // 4096
assert f'fhdr.nvalid = {pages}\nfhdr.nused = {pages}\n' in summary

# Verify both physical data blocks independently from the guest read path.
i = 1049
name = f'n{i:05d}-' + chr(97 + i % 26) * 93
listing = db(parent + '/' + name, 'bmap')
print(listing, end='')
with image.open('rb') as raw:
    for logical, delta, expected in [(0, 0, f'{last}/{i}'.encode()),
                                     (2**32 + 7, 31, b'HIGHEND')]:
        match = re.search(fr'^data offset {logical} startblock \d+ '
                          r'\((\d+)/(\d+)\) count 1 flag 0$', listing, re.M)
        assert match, listing
        ag, rel = map(int, match.groups())
        block = ag * info['agblocks'] + rel
        assert ag == last and rel < info['agblocks']
        assert 2**32 < block < info['dblocks']
        offset = block * info['blocksize'] + delta
        raw.seek(offset)
        assert raw.read(len(expected)) == expected
        print(f'Last AG {ag}, logical byte {logical*4096 + delta}, '
              f'physical byte {offset}, payload {expected!r}')
