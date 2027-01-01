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
if info['versionnum'] & 15 == 4:
    targets = {f'd{i}/data': f'group{i}\n'.encode() for i in range(48)}
    for i in [1, count - 1]:
        targets[f'd{i}/data'] = f'GROUP{i}\n'.encode()
        targets[f'd{i}/reuse'] = b'REUSED'
        targets[f'd{i}/check'] = bytes((j * 13 + 19) % 251 for j in range(123))
else:
    data = bytes((i * 13 + 19) % 251 for i in range(4096))
    targets = {f'g{i}': data for i in range(55)}

seen = set()
with image.open('rb') as raw:
    for name, payload in targets.items():
        listing = db('path /'+name, 'bmap')
        pair = re.search(r'data offset 0 startblock \d+ \((\d+)/(\d+)\)', listing)
        if not pair:
            raise ValueError((name, listing))
        ag, rel = map(int, pair.groups())
        block = ag * info['agblocks'] + rel
        assert ag < count and rel < info['agblocks'] and block < info['dblocks']
        raw.seek(block * 4096)
        assert raw.read(len(payload)) == payload, name
        if name.endswith('/check'):
            expected = int(name.split('/')[0][1:])
            assert ag == expected
            high = re.search(r'data offset 4294967297 startblock \d+ \((\d+)/(\d+)\) count 1 flag 0', listing)
            high_ag, high_rel = map(int, high.groups())
            assert high_ag == expected and high_rel < info['agblocks']
            high_block = high_ag * info['agblocks'] + high_rel
            assert high_block < info['dblocks']
            raw.seek(high_block * 4096)
            assert raw.read(4096) == bytes(31) + b'HIGH' + bytes(4061)
            if ag == count - 1:
                assert high_block > 2**32
            print(name, 'physical marker byte', high_block * 4096 + 31)
        if ag == count-1 and ag not in seen:
            print(f'Last AG {ag}, /{name}, physical byte {block*4096}')
            assert block > 2**32
        seen.add(ag)
assert count-1 in seen
print(len(targets), 'payloads checked in',len(seen),'allocation groups')
