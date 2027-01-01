#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Verify actual byte addresses using captured xfs_db geometry and maps.

The encoded XFS startblock includes a power-of-two AG stride; the disk
address instead uses the actual (possibly non-power-of-two) agblocks.
These checks consume the logs of offline regular disposable images.
"""
from pathlib import Path
import re
import sys

geometry_log = Path(sys.argv[1]).read_text()
mapping_log = Path(sys.argv[2]).read_text()
geometry = {name: int(value) for name, value in
            re.findall(r'^(\w+) = (\d+)$', geometry_log, re.M)}
assert geometry['dblocks'] > 2**32
record = re.search(r'data offset 0 startblock \d+ \((\d+)/(\d+)\) count (\d+) flag 0', mapping_log)
assert record is not None, 'expected initialized payload extent'
allocation_group, block_in_group, extent_blocks = map(int, record.groups())
assert allocation_group == geometry['agcount'] - 1
assert block_in_group < geometry['agblocks'] and extent_blocks >= 1
physical_byte = (allocation_group * geometry['agblocks'] + block_in_group) * 4096
assert 2**44 < physical_byte < geometry['dblocks'] * 4096
assert (physical_byte + extent_blocks * 4096) <= geometry['dblocks'] * 4096
print(f'PHYSICAL_NAMESPACE_PASS byte={physical_byte} AG={allocation_group} relative_block={block_in_group}')
