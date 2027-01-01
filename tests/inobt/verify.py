"""Check the high AG with both a raw INOBT walker and read-only xfs_db."""
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import sys


def check(image):
    if not stat.S_ISREG(image.lstat().st_mode):
        raise SystemExit("Expected an offline regular image")
    parts = image.name.split('-')
    deep = 'deep' in parts
    replay = 'fault' in parts
    after = parts[-1] in ('14.5', '15.2')
    seeds = 24510 if deep else 16318
    files = (1 if replay else 130) if after else 0
    expected = seeds + 2 + 64 * ((files + 63) // 64)
    with image.open('rb') as raw:
        sb = raw.read(512)
        assert sb[:4] == b'XFSB' and sb[101] & 15 == 4
        size, blocks = struct.unpack_from('>IQ', sb, 4)
        width, groups = struct.unpack_from('>II', sb, 84)
        last = groups - 1
        assert last == (18 if parts[0] == 'dec' else 31)
        assert size == 4096 and blocks * size == image.stat().st_size
        assert blocks - last * width <= width
        base = last * width
        assert base > 2**32
        raw.seek(base * size + 1024)
        agi = raw.read(512)
        magic, version, seq, length, count, root, height, free = struct.unpack_from('>4s7I', agi)
        assert (magic, version, seq, length) == (b'XAGI', 1, last, blocks - base)
        assert count == expected and free == count - seeds - 2 - files
        assert height == (2 if after or deep else 1)
        leaves = []
        chunks = []
        seen = set()

        def walk(block, level):
            assert 3 <= block < length and block not in seen
            seen.add(block)
            raw.seek((base + block) * size)
            page = raw.read(size)
            magic, depth, nr, left, right = struct.unpack_from('>4sHHII', page)
            assert magic == b'IABT' and level == depth
            if level:
                assert left == right == 0xffffffff and 2 <= nr <= 510
                keys = struct.unpack_from(f'>{nr}I', page, 16)
                children = struct.unpack_from(f'>{nr}I', page, 16 + 510 * 4)
                for key, child in zip(keys, children):
                    assert walk(child, level - 1) == key
                return keys[0]
            assert 127 <= nr <= 255
            leaves.append((block, left, right, nr))
            for i in range(nr):
                start, available, mask = struct.unpack_from('>IIQ', page, 16 + i * 16)
                assert available == mask.bit_count()
                assert start + 64 <= length << sb[123]
                assert not chunks or start >= chunks[-1][0] + 64
                chunks.append((start, mask))
            return chunks[-nr][0]

        walk(root, height - 1)
        assert len(chunks) * 64 == count and sum(m.bit_count() for _, m in chunks) == free
        links = [0xffffffff] + [leaf[0] for leaf in leaves] + [0xffffffff]
        for j, (_, left, right, _) in enumerate(leaves):
            assert (left, right) == (links[j], links[j+2])
        print(image.name, 'AG', last, 'root', root, 'levels', height,
              'leaf counts', [leaf[3] for leaf in leaves], 'inodes', count, 'free', free)
        if not after:
            return

        # Validate all new inode numbers and map the sparse marker separately.
        args = ['xfs_db', '-f', '-r']
        for i in range(files):
            length = (255, 7, 100)[i % 3]
            name = 'recovered' if replay else f'n{i:05d}-' + chr(97 + i % 26) * (length - 7)
            args.extend(['-c', f'path /d{last}/{name}', '-c', 'inode'])
        listing = subprocess.check_output(args + ['-c', 'bmap', str(image)], text=True,
                                          env=dict(os.environ, LC_ALL='C'))
        numbers = re.findall(r'current inode number is (\d+)', listing)
        assert len(numbers) == len(set(numbers)) == files
        shift = sb[123] + sb[124]
        for ino in map(int, numbers):
            assert ino >> shift == last
            rel = ino - (last << shift)
            assert any(start <= rel < start + 64 and not mask & (1 << (rel - start))
                       for start, mask in chunks)
        if replay:
            return
        pair = re.search(r'data offset 4294967303 startblock \d+ \((\d+)/(\d+)\) count 1 flag 0', listing)
        assert pair and int(pair[1]) == last
        block = base + int(pair[2])
        assert 2**32 < block < blocks
        raw.seek(block * size + 31)
        assert raw.read(7) == b'HIGHEND'
        print(files, 'distinct allocated inodes in AG', last,
              'HIGHEND at physical byte', block * size + 31)


if __name__ == '__main__':
    if not __debug__ or len(sys.argv) < 2:
        raise SystemExit('Run python3 verify.py IMAGE ... with assertions enabled')
    for argument in sys.argv[1:]:
        check(Path(argument))
