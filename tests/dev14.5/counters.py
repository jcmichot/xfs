#!/usr/bin/env python3
"""Compare on-disk XFS counters before and after the namespace test."""
import re
import sys
from pathlib import Path

def counters(path):
    data = Path(path).read_text()
    return {key: int(re.search(rf"^{key} = (\d+)$", data, re.M).group(1))
            for key in ("icount", "ifree", "fdblocks")}

before, after = map(counters, sys.argv[2:4])
used_before = before["icount"] - before["ifree"]
used_after = after["icount"] - after["ifree"]
freed = after["fdblocks"] - before["fdblocks"]
if sys.argv[1] == "v4":
    # 1,916 retired objects in the rsync tree; 140 old children in the
    # replacement victim; one surviving new payload. No net change
    # for the two replacements' inode identities.
    assert used_before - used_after == 2055, (before, after)
    # The fixture contains 1,200 two-block files and two BMAP files
    # of at least 64 blocks each, plus directory/index metadata.
    assert freed >= 2528, (before, after)
elif sys.argv[1] == "v5":
    assert used_before == used_after, (before, after)
elif sys.argv[1] == "v5-retire":
    assert used_before - used_after == 853, (before, after)
else:
    raise ValueError("expected v4 or v5")
print(f"COUNTERS_OK used_inodes={used_before}->{used_after} "
      f"free_blocks={before['fdblocks']}->{after['fdblocks']} delta={freed}")
