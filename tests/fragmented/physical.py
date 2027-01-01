"""Offline geometry and payload check for the V4 fragmented fixtures."""
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

if not __debug__:
    raise SystemExit("Run with Python assertions enabled")
image = Path(sys.argv[1])
mode = sys.argv[2]
assert mode in ('before', 'after', 'deep-before', 'deep-after')
assert stat.S_ISREG(image.lstat().st_mode)


def db(*commands):
    cmd = ["xfs_db", "-r", "-f"]
    for c in commands:
        cmd.extend(["-c", c])
    return subprocess.check_output(cmd + [str(image)], text=True,
                                   env=dict(os.environ, LC_ALL='C'))


fields = db("sb", "p agblocks agcount blocksize dblocks")
info = {k: int(v) for k, v in re.findall(r'^(\w+) = (\d+)$', fields, re.M)}
assert info['blocksize'] == 4096
last = info['agcount'] - 1
assert last in (18, 31)
print(mode, fields, sep='\n', end='')


def decode(name, level):
    path = f'/d{last}/{name}'
    info = db('path ' + path, 'p core.format core.nblocks core.nextents',
              'p u', 'bmap')
    values = dict(re.findall(r'^([.\w]+) = (\d+)', info, re.M))
    assert int(values['core.format']) == (3 if level else 2)
    assert int(values.get('u.bmbt.level', 0)) == level
    runs = [tuple(map(int, row)) for row in re.findall(
        r'data offset (\d+) startblock \d+ \((\d+)/(\d+)\) count (\d+) flag (\d+)', info)]
    assert len(runs) == int(values['core.nextents'])
    nodes = int(values['core.nblocks']) - sum(r[3] for r in runs)
    print(path, 'extents', len(runs), 'unwritten', sum(r[4] for r in runs),
          'BMAP level', level, 'external nodes', nodes)
    return runs, nodes


def read_block(raw, runs, logical):
    for start, ag, rel, count, unwritten in runs:
        if start <= logical < start + count:
            assert ag == last and not unwritten
            assert rel + count <= info['agblocks']
            physical = ag * info['agblocks'] + rel + logical - start
            assert 2**32 < physical < info['dblocks']
            raw.seek(physical * 4096)
            return physical * 4096, raw.read(4096)
    raise ValueError(f"No mapping at logical block {logical}")


deep = mode.startswith('deep')
records, nodes = decode('original', 2 if deep else 1)
if mode.endswith('before'):
    assert any(r[4] for r in records)
    sys.exit(0)

with image.open('rb') as raw:
    if deep:
        assert nodes > 35
        assert read_block(raw, records, 3600)[1][:4] == b'EDIT'
        assert read_block(raw, records, 3601)[1] == bytes(11) + b'FILL' + bytes(4081)
    else:
        assert read_block(raw, records, 20)[1][:5] == b'BSDUX'
        assert read_block(raw, records, 21)[1] == bytes(17) + b'INIT' + bytes(4075)
        frag, pages = decode('fragment', 1)
        assert pages == 3 and len(frag) == 521
        for i in range(521):
            assert read_block(raw, frag, 2 * i)[1] == b'DATA' + bytes(4092)
        small, pages = decode('collapse', 0)
        assert len(small) == 2 and pages == 0
    for i in range(300 if deep else 1):
        offset, data = read_block(raw, records, 2**32 + 7 + i * 2)
        expected = b'HIGHTAIL' if not deep else (b'TA' if i == 299 else b'TAIL')
        assert data[:31] == bytes(31)
        assert data[31:31 + len(expected)] == expected
        if deep and i == 299:
            assert data[33:38] == bytes(5)
    print('Last verified marker byte offset', offset + 31)
