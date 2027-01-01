"""Audit saved test transcripts without starting guests or accessing images."""
from pathlib import Path
import re

base = Path(__file__).parent
if not __debug__:
    raise SystemExit("Assertions required")


def read(name):
    return (base / name).read_text()


status = read('status.txt')
reports = list(base.glob('*.repair'))
assert len(reports) == 26 and status.count('xfs_repair -n OK') == 26
for report in reports:
    assert 'xfs_repair -n OK ' + report.stem + '\n' in status
    contents = report.read_text()
    assert 'Phase 7' in contents and 'No modify flag set' in contents
    for line in contents.splitlines():
        if 'sector size mismatch' not in line:
            assert not re.search('bad |corrupt|would |warning|incorrect|error|mismatch|invalid',
                                 line, re.I), (report, line)
for version in ('14.5', '15.2'):
    for job in ('normal', 'extra', 'fault'):
        assert f'PASS-{version}-{job}' in status
        log = read(f'{version}-{job}.txt')
        assert f'FreeBSD {version}-RELEASE' in log and 'panic:' not in log
    normal = read(f'{version}-normal.txt')
    assert normal.count('PASS d') == 8 and 'DONE_INOBT' in normal
    extra = read(f'{version}-extra.txt')
    assert 'SPAN_OK' in extra and 'DONE_EXTRA' in extra
    for op in ('CREATE', 'APPEND', 'TRUNCATE', 'SPARSE', 'MULTI'):
        assert normal.count(op + '_OK') == 1 and extra.count(op + '_OK') == 3
    linux = read(f'{version}-check.txt')
    assert linux.count('VERIFIED-') == 5
    assert linux.count('SEED_OK 16318') == linux.count('SEED_OK 24510') == 2
    assert read(f'{version}-extracheck.txt').count('VERIFIED-') == 4
    assert read(f'{version}-fault.txt').count('COMMIT durable') == 4
    replay = read(f'{version}-replay.txt')
    assert replay.count('Ending recovery') == replay.count('REPLAY_OK-') == 4
assert read('maps.txt').count('130 distinct allocated inodes') == 8
assert read('extra-maps.txt').count('55 payloads checked') == 8
assert read('extra-maps.txt').count('105 MiB verified across 2 AGs') == 2
assert read('split.txt').count('130051 records verified') == 4
print('Verified 18 clean image reports, 8 post-replay reports and 4 simulated splits.')
