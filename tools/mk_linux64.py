#!/usr/bin/env python3
"""Build a disposable SATA root with the host's x86-64 glibc userland."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sysconfig
import tempfile

from mk_efi_image import MIB, check_output, populate, run


PROGRAMS = ('bash ls wc cat sort head tail tr seq printf cut env echo uniq date mkdir rmdir '
            'stat cp rm mv pwd uname sleep true false python3 gcc as ld').split()


def output(*command):
    return subprocess.check_output(command, text=True, env={**os.environ, 'LC_ALL': 'C'}).strip()


def build(tree, probe, stage4=None):
    def install(source, target=None):
        source = Path(source)
        dest = tree / str(target or source).lstrip('/')
        if not dest.exists():
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(source, dest)
        return dest

    def binary(source, target=None):
        dest = install(source, target)
        with dest.open('rb') as file:
            header = file.read(20)
        if header[:6] != b'\x7fELF\2\1' or header[18:] != b'\x3e\0':
            raise ValueError(f'expected x86-64 Linux ELF: {source}')
        # Use only the host's trusted system binaries and the locally built probe.
        for line in output('ldd', str(source)).splitlines():
            if 'not found' in line:
                raise RuntimeError(line)
            match = re.search(r'(/\S+)\s+\(0x', line)
            if match:
                lib = Path(match[1])
                install(lib)
                install(lib, 'usr/lib/' + lib.name)
        return dest

    for name in PROGRAMS:
        binary('/usr/bin/' + name)
    install('/usr/bin/bash', 'bin/bash')
    install('/lib64/ld-linux-x86-64.so.2')
    binary(probe, 'usr/bin/stage3')

    if stage4:
        for name in ('id', 'whoami', 'chmod'):
            binary('/usr/bin/' + name)
        for name in ('login', 'pkg', 'tone', 'wifi'):
            binary(stage4 / name, 'usr/bin/' + name)
        install('stage4/pkg.py', 'usr/lib/pkg.py')
        (tree / 'etc/inittab').write_text((tree / 'etc/inittab').read_text().replace('console::respawn:/bin/sh', 'console::respawn:/usr/bin/login'))
        (tree / 'etc/first-boot').touch()
        (tree / 'etc/passwd').write_text('root:x:0:0:root:/root:/bin/sh\nuser:x:1000:1000:User:/home/user:/bin/sh\n')
        (tree / 'etc/group').write_text('root:x:0:\nuser:x:1000:\n')
        (tree / 'etc/profile').write_text('export PATH=/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin:/usr/local/sbin:/opt/bin\nexport SHELL=/bin/sh EDITOR=/usr/bin/edit TMPDIR=/tmp\n')
        (tree / 'home/user').mkdir(mode=0o700)
        (tree / 'opt/bin').mkdir()
        for module in (Path(sysconfig.get_path('stdlib')) / 'lib-dynload').glob('_sha2.*.so'):
            binary(module, module.with_name('_sha2.so'))

    # Keep the pure Python standard library and selected C modules, excluding
    # host-specific third-party packages, caches, test trees and GUI libraries.
    stdlib = Path(sysconfig.get_path('stdlib'))
    for root, dirs, files in os.walk(stdlib):
        dirs[:] = [d for d in dirs if d not in {'site-packages', 'dist-packages', '__pycache__',
                                              'test', 'tests', 'idlelib', 'tkinter', 'ensurepip', 'Tools'}]
        for filename in files:
            if filename.endswith('.py'):
                install(Path(root) / filename)
    for name in 'math _json select _struct _random _bisect binascii zlib fcntl array _datetime _socket'.split():
        for module in (stdlib / 'lib-dynload').glob(name + '.*.so'):
            binary(module, module.with_name(name + '.so'))

    # Retain GCC's configured search path and the system linker scripts.
    gccdir = Path(output('gcc', '-print-libgcc-file-name')).parent
    for name in ['cc1', 'collect2', 'liblto_plugin.so', 'lto-wrapper']:
        binary(output('gcc', '-print-file-name=' + name))
    for pattern in ['crt*.o', 'libgcc*.a', 'libgcc*.so', 'libatomic*.so', 'libatomic*.a', 'include/*.h']:
        for source in gccdir.glob(pattern):
            install(source)
    for name in ('crt1.o Scrt1.o crti.o crtn.o libc.so libc_nonshared.a libgcc_s.so.1 '
                 'ld-linux-x86-64.so.2 libatomic.so.1 libm.so libm.so.6').split():
        path = Path(output('gcc', '-print-file-name=' + name))
        if path.is_absolute():
            install(path.resolve(), os.path.normpath(path))
    # Include the host header dependencies of a small C development environment.
    headers = 'stdio stdlib stdint stddef limits string errno math unistd pthread time signal fcntl poll sys/epoll sys/select'
    text = ''.join(f'#include <{h}.h>\n' for h in headers.split())
    deps = subprocess.check_output(['gcc', '-M', '-x', 'c', '-'], text=True, input=text)
    for path in deps.replace('\\\n', ' ').split()[1:]:
        install(path)
    (tree / 'root/hello.c').write_text('#include <stdio.h>\nint main(void) { printf("GCC result %d\\n", 6 * 7); return 0; }\n')
    (tree / 'root/demo.py').write_text('import json, math\nprint(json.dumps({"factorial": math.factorial(7)}))\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--stage4', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('probe', type=Path)
    parser.add_argument('programs', type=Path, nargs='+')
    args = parser.parse_args()
    check_output(args.output)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        tree = Path(tmp) / 'tree'
        tree.mkdir()
        populate(tree, args.programs, [])
        build(tree, args.probe, args.stage4)
        if args.stage4:
            if os.geteuid() != 0:
                raise RuntimeError('run the stage4 image builder under fakeroot')
            for path in tree.rglob('*'):
                os.chown(path, 0, 0)
            os.chown(tree / 'home/user', 1000, 1000)
        image = Path(tmp) / 'linux.img'
        with image.open('wb') as file:
            file.truncate(192 * MIB)
        run('mkfs.ext2', '-q', '-F', '-b', '1024', '-I', '128', '-m', '0',
            '-O', 'none,filetype,sparse_super,large_file', '-L', 'AKAOS', '-d', tree, image)
        run('e2fsck', '-fn', image)
        os.replace(image, args.output)
