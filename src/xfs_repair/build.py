#!/usr/bin/env python3
"""Build the native XFS repair engine using upstream source lists."""
import concurrent.futures, os, re, subprocess, pathlib, sys
root = pathlib.Path(__file__).resolve().parent
src = root / 'xfsprogs-6.13.0'
out = root / 'obj'
out.mkdir(exist_ok=True)
os.chdir(src)
cc = os.environ.get('CC', 'cc')
base = [cc, '-O2', '-g', '-DNDEBUG', '-D_LGPL_SOURCE', '-D_FILE_OFFSET_BITS=64',
        '-DVERSION="6.13.0-FreeBSD-geom-alpha"', '-DPACKAGE="xfsprogs"', '-DLOCALEDIR="/usr/local/share/locale"',
        '-DHAVE_MEMFD_CREATE', '-DHAVE_LIBURCU_ATOMIC64',
        '-funsigned-char', '-fno-strict-aliasing', '-Wno-address-of-packed-member',
        '-Icompat', '-Iinclude', '-Ilibxfs', '-I.', '-I'+str(root / 'urcu/usr/local/include')]
# Generate the upstream CRC table using the build host's compiler.
subprocess.run([os.environ.get('BUILD_CC','cc'),'-Icompat','-o',str(out/'gen_crc'), 'libfrog/gen_crc32table.c'], check=True)
with open('libfrog/crc32table.h', 'w') as f:
    subprocess.run([str(out/'gen_crc')], stdout=f, check=True)
files = []
for directory in ['libxfs', 'libxlog', 'libxcmd', 'libfrog', 'repair']:
    make = (src / directory / 'Makefile').read_text().replace('\\\n',' ')
    cfiles = re.search(r'^CFILES\s*=\s*(.*)$', make, re.M).group(1).split()
    if directory == 'libfrog':
        cfiles = [c for c in cfiles if c not in ('linux.c','paths.c','bulkstat.c','file_exchange.c','fsproperties.c','fsprops.c','getparents.c','scrub.c')] + ['freebsd.c']
    files += [directory+'/'+c for c in cfiles]
def compile_one(c):
    obj = out / (c.replace('/','_')+'.o')
    cmd = base + ['-c', c, '-o', str(obj)]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (out/(obj.name+'.log')).write_text(r.stdout)
    return c, obj, r.returncode
with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
    results = list(pool.map(compile_one, files))
failed = [c for c,o,rc in results if rc]
print('Failed:', len(failed), '/', len(results), ':', ' '.join(failed))
if failed: sys.exit(1)
libs = root/'urcu/usr/local/lib'
subprocess.run([cc, '-static', '-o', str(root/'xfs_repair'), *[str(o) for c,o,rc in results],
                '-L'+str(libs), '-lurcu', '-lurcu-cds', '-lurcu-common', '-lpthread', '-lrt', '-lgeom', '-lbsdxml', '-lsbuf', '-lm'], check=True)
