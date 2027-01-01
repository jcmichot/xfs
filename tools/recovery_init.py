"""Build a minimal Linux recovery guest from a matching Debian kernel tree."""
import lzma
from pathlib import Path
import re
import sys

modules, busybox, output = map(Path, sys.argv[1:4])
files = {p.name.split('.')[0].replace('-', '_'): p
         for p in modules.rglob('*.ko*') if p.is_file()}
archive = bytearray()


def add(name, data=b'', mode=0o100755):
    encoded = name.encode() + b'\0'
    fields = [len(archive)+1, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(encoded), 0]
    archive.extend(b'070701' + ''.join(f'{v:08x}' for v in fields).encode())
    archive.extend(encoded)
    archive.extend(bytes(-len(archive) % 4))
    archive.extend(data)
    archive.extend(bytes(-len(archive) % 4))


for directory in ['proc', 'sys', 'dev', 'mnt', 'bin']:
    add(directory, mode=0o40755)
add('bin/busybox', busybox.read_bytes())
add('bin/sh', b'busybox', 0o120777)
loaded = set()
commands = []


def include(name):
    if name in loaded:
        return
    loaded.add(name)
    path = files[name]
    data = lzma.open(path).read() if path.suffix == '.xz' else path.read_bytes()
    deps = re.search(rb'\x00depends=([^\x00]*)', data)
    if deps:
        for dep in deps[1].decode().split(','):
            if dep:
                include(dep.replace('-', '_'))
    add(name+'.ko', data)
    commands.append('insmod /'+name+'.ko')


for mod in ['virtio_pci', 'virtio_blk', 'crc32c_generic', 'xfs']:
    if mod in files:
        include(mod)
init = Path(__file__).with_name('recovery_init.sh').read_text()
init = init.replace('# LOAD_MODULES', '\n'.join(commands))
add('init', init.encode())
add('TRAILER!!!', mode=0)
with output.open('xb') as f:
    f.write(archive)
