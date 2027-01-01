#!/usr/bin/env python3
"""Replay guest-reported changed blocks ONLY onto newly-created scratch copies."""
import pathlib, re, sys, os, shutil, subprocess
source_dir, log, out_dir = map(pathlib.Path,sys.argv[1:])
out_dir.mkdir(exist_ok=True)
phase = None
seen = {}
completed = set()
with log.open(errors='replace') as f:
    for line in f:
        line = line.strip()
        m = re.fullmatch(r'(BEFORE_REPAIR|CHANGED) (v[45]-bad)',line)
        if m:
            phase = m.groups()
            seen[phase] = []
            continue
        if phase and line == 'END_'+phase[0]+' '+phase[1]:
            completed.add(phase)
            phase = None
            continue
        if phase and line.startswith('BLOCK '):
            m = re.fullmatch(r'BLOCK ([0-9]+) ([0-9a-f]{8192})',line)
            if not m: raise ValueError('bad block record')
            off = int(m[1])
            if off % 4096 or off >= 512*1024**2: raise ValueError('bad offset')
            seen[phase].append((off,bytes.fromhex(m[2])))
for kind in ['v5-bad','v4-bad']:
    assert ('BEFORE_REPAIR',kind) in completed
    assert not seen['BEFORE_REPAIR',kind], 'no-modify changed data'
    assert ('CHANGED',kind) in completed
    records = seen['CHANGED',kind]
    assert records and len(set(o for o,d in records)) == len(records)
    src = source_dir / ('native-'+kind+'.img')
    dst = out_dir / (kind+'.img')
    if dst.exists(): raise FileExistsError(dst)
    # Copy to a fresh regular sparse image, never write the original.
    subprocess.run(['cp','--sparse=always','--',str(src),str(dst)],check=True)
    with dst.open('r+b') as f:
        for off, data in records:
            f.seek(off)
            f.write(data)
        f.flush(); os.fsync(f.fileno())
    with (out_dir/(kind+'.repair')).open('wb') as f:
        subprocess.run(['xfs_repair','-n','-f',str(dst)],stdout=f,stderr=f,check=True)
    print(f'{kind}: no-modify unchanged; {len(records)} repaired blocks; Debian xfs_repair -n PASS')
