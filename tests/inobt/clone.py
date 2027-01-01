"""From the fixture directory, clone offline Linux inputs for each guest."""
import errno
import os
import stat
from pathlib import Path


def clone(name, suffix):
    source = Path(name)
    if not stat.S_ISREG(source.lstat().st_mode):
        raise SystemExit("Expected a regular fixture")
    # Exclusive creation keeps an earlier run intact.
    with source.open('rb', buffering=0) as src, open(name + suffix, 'xb') as dst:
        dst.truncate(os.fstat(src.fileno()).st_size)
        pos = 0
        while True:
            try:
                first = os.lseek(src.fileno(), pos, os.SEEK_DATA)
            except OSError as exc:
                if exc.errno == errno.ENXIO:
                    break
                raise
            pos = os.lseek(src.fileno(), first, os.SEEK_HOLE)
            if pos <= first:
                raise RuntimeError("Invalid sparse range")
            src.seek(first)
            dst.seek(first)
            while first < pos:
                data = src.read(min(pos - first, 1048576))
                if not data:
                    raise RuntimeError("Short read")
                dst.write(data)
                first += len(data)


if __name__ == '__main__':
    import sys
    for name in ('dec', 'bin'):
        if sys.argv[1:] == ['deepen']:
            clone(name, '-deep')
        elif sys.argv[1:] == ['guests']:
            for release in ('14.5', '15.2'):
                for suffix in ('', '-deep'):
                    clone(name + suffix, '-' + release)
                    clone(name + suffix, '-fault-' + release)
        else:
            raise SystemExit('Specify deepen or guests')
