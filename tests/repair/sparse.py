#!/usr/bin/env python3
"""Encode a regular sparse image as little-endian offset/length records."""
import os, struct, sys, errno
with open(sys.argv[1], 'rb', buffering=0) as f, open(sys.argv[2], 'wb') as out:
    sz = os.fstat(f.fileno()).st_size
    out.write(struct.pack('<Q', sz))
    p = 0
    while p < sz:
        try:
            p = os.lseek(f.fileno(), p, os.SEEK_DATA)
        except OSError as e:
            if e.errno == errno.ENXIO: break
            raise
        end = os.lseek(f.fileno(), p, os.SEEK_HOLE)
        while p < end:
            f.seek(p)
            b = f.read(min(end-p, 65536))
            if not b: raise IOError("short read")
            if any(b):
                out.write(struct.pack('<QI', p, len(b)))
                out.write(b)
            p += len(b)
    out.write(struct.pack('<QI', 0, 0))
