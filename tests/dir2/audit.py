"""Check the evidence shipped with this snapshot. No guest or disk access."""
from pathlib import Path
import re

base = Path(__file__).parent


def read(name):
    return (base / name).read_text()


status = read('status.txt')
assert status.count('xfs_repair -n status 0') == 22
assert len(list(base.glob('*.repair'))) == 22
for release in ('14.5', '15.2'):
    normal = read(f'{release}-normal.txt')
    extra = read(f'{release}-extra.txt')
    for log, runs in [(normal, 1), (extra, 3)]:
        assert f'FreeBSD {release}-RELEASE' in log
        for op in ('CREATE', 'APPEND', 'TRUNCATE', 'SPARSE', 'MULTI'):
            assert log.count(op + '_OK') == runs
        assert 'panic:' not in log
    assert 'SPAN_OK' in extra and 'DONE_EXTRA' in extra
    assert 'DONE_DIR2' in normal and normal.count('V4_OK') == 2
    assert normal.count('count=1050') == 4 and normal.count('PASS d') == 16
    linux = read(f'{release}-check.txt')
    assert linux.count('PASS d') == 8 and linux.count('VERIFIED-') == 3
    assert read(f'{release}-extracheck.txt').count('VERIFIED-') == 4
    for label in ('fault', 'leaffault'):
        assert read(f'{release}-{label}.txt').count('COMMIT durable') == 2
    for label in ('replay', 'replayleaf'):
        log = read(f'{release}-{label}.txt')
        assert log.count('Ending recovery') == 2
        assert len(re.findall(r'^REPLAY_.*OK', log, re.M)) == 2
    for file in sorted(base.glob(release + '-*.repair')):
        log = file.read_text()
        assert 'Phase 7' in log and 'No modify flag set' in log, file
        for line in log.splitlines():
            if 'sector size mismatch' in line:
                continue
            assert not re.search('bad |corrupt|would |warning|incorrect|error|mismatch|invalid',
                                 line, re.I), (file, line)
    for name in ('ld', 'lb', 'extra'):
        assert '55 payloads checked' in read(f'{release}-{name}.map')
    assert '105 MiB verified across 2 AGs' in read(f'{release}-span.map')
maps = read('maps.txt')
assert maps.count("payload b'HIGHEND'") == 4
assert maps.count('55 payloads checked') == 2
assert read('replay-maps.txt').count('nhdr.info.magic = 0xfebe') == 4
print('Verified saved transcripts for two FreeBSD releases, 14 clean images, '
      '8 Linux replays and 22 offline reports.')
