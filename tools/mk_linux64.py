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

from mk_efi_image import MIB, check_output, populate, run, set_image_owners


PROGRAMS = ('bash ls wc cat sort head tail tr seq printf cut env echo uniq date mkdir rmdir '
            'stat cp rm mv pwd uname sleep true false python3 gcc as ld '
            'chmod chown sed awk diff cmp tee xargs basename dirname realpath readlink '
            'md5sum sha1sum sha256sum od hexdump base64 nl paste comm split fold shuf join '
            'truncate printenv du dd mktemp sync expr yes timeout nproc kill tree tar '
            'gzip bzip2 xz').split()

# Stage4 tools are included in the persistent-root upgrade manifest as well.
STAGE4_SHELLS = ('bash', 'zsh', 'fish')
STAGE4_TOOLS = ('grep find file xxd strings less nano jq bc dc patch diff3 '
                'zip unzip cpio zstd lz4 bunzip2 bzcat unxz xzcat '
                'tac rev tsort expand unexpand cksum sha224sum sha384sum sha512sum '
                'numfmt factor pathchk test printenv chgrp iconv tty stty clear tput').split()
MAGIC_DATABASES = ('/usr/share/file/misc/magic.mgc', '/usr/share/misc/magic.mgc',
                   '/usr/share/file/magic.mgc', '/usr/share/magic.mgc')


def output(*command, library_path=None):
    env = {**os.environ, 'LC_ALL': 'C'}
    if library_path is not None:
        env['LD_LIBRARY_PATH'] = str(library_path)
    return subprocess.check_output(command, text=True, env=env).strip()


def build(tree, probe, stage4=None, hyprland=False, hyprland_build=None, aquamarine_lib=None):
    def install(source, target=None):
        source = Path(source)
        dest = tree / str(target or source).lstrip('/')
        if not dest.exists():
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(source, dest)
        return dest

    def binary(source, target=None, manifest=None, library_path=None, skip_library=None):
        dest = install(source, target)
        if manifest is not None:
            manifest.add(str(dest.relative_to(tree)))
        with dest.open('rb') as file:
            header = file.read(20)
        if header[:6] != b'\x7fELF\2\1' or header[18:] != b'\x3e\0':
            raise ValueError(f'expected x86-64 Linux ELF: {source}')
        # Use only the host's trusted system binaries and the locally built probe.
        for line in output('ldd', str(source), library_path=library_path).splitlines():
            if 'not found' in line:
                raise RuntimeError(line)
            # Keep the ELF interpreter's requested path as well as its resolved
            # host path (for example /lib64/ld-linux... => /usr/lib64/ld-linux...).
            for match in re.finditer(r'(/\S+)\s+(?:=>|\(0x)', line):
                lib = Path(match[1])
                if lib.name == skip_library:
                    continue
                for dependency in (install(lib), install(lib, 'usr/lib/' + lib.name)):
                    if manifest is not None:
                        manifest.add(str(dependency.relative_to(tree)))
        return dest

    def shell_runtime():
        files = set()
        for name in STAGE4_SHELLS:
            binary('/usr/bin/' + name, 'bin/' + name, manifest=files)

        # Keep the versioned module paths baked into the host Zsh binary.
        version = output('/usr/bin/zsh', '--version').split()[1]
        module_roots = [Path('/usr/lib/zsh'), *Path('/usr/lib').glob('*/zsh')]
        modules = [module for base in module_roots
                   for module in (base / version / 'zsh').rglob('*.so')]
        if not any(module.name == 'zle.so' for module in modules):
            raise RuntimeError('Stage4 requires the host Zsh line editor module (zsh/zle.so)')
        for module in modules:
            binary(module, manifest=files)

        # Standard functions support autoloads, shell completion, and prompts.
        # Keep local shell startup files and vendor extensions out of the image.
        for directory in (Path('/usr/share/zsh/functions'),
                          Path('/usr/share/fish/functions'),
                          Path('/usr/share/fish/completions')):
            for path in sorted(directory.rglob('*')):
                if path.is_file():
                    files.add(str(install(path).relative_to(tree)))
        fish_config = Path('/usr/share/fish/config.fish')
        if fish_config.is_file():
            files.add(str(install(fish_config).relative_to(tree)))

        for name in ('dumb', 'linux', 'vt100', 'xterm', 'xterm-256color'):
            for base in (Path('/usr/share/terminfo'), Path('/lib/terminfo'), Path('/etc/terminfo')):
                for folder in (name[0], f'{ord(name[0]):02x}'):
                    path = base / folder / name
                    if path.is_file():
                        dest = install(path, 'usr/share/terminfo/' + folder + '/' + name)
                        files.add(str(dest.relative_to(tree)))
                        break
                else:
                    continue
                break
            else:
                raise RuntimeError(f'Stage4 requires the host terminfo entry for {name}')
        (tree / 'etc/shells.files').write_text('\n'.join(sorted(files)) + '\n')

    app_files = {'usr/lib/pkg.py'} if stage4 else None
    for name in PROGRAMS:
        binary('/usr/bin/' + name, manifest=app_files)
    if stage4:
        shell_runtime()
    else:
        install('/usr/bin/bash', 'bin/bash')
    install('/lib64/ld-linux-x86-64.so.2')
    binary(probe, 'usr/bin/stage3')

    if stage4:
        wayland_files = set()
        if Path('/usr/bin/wayland-info').is_file():
            binary('/usr/bin/wayland-info', manifest=wayland_files)
        binary('/usr/bin/weston-simple-shm', manifest=wayland_files)
        binary(stage4 / 'wayland-demo', 'usr/bin/wayland-demo', manifest=wayland_files)
        (tree / 'etc/wayland.files').write_text('\n'.join(sorted(wayland_files)) + '\n')
        for name in ('id', 'whoami'):
            binary('/usr/bin/' + name, manifest=app_files)
        for name in ('pkg', 'tone', 'wifi', 'wlan', 'drm-run', 'drm-demo'):
            binary(stage4 / name, 'usr/bin/' + name, manifest=app_files)
        for name in ('sqlite3', 'curl', 'git'):
            binary('/usr/bin/' + name, manifest=app_files)
        for name in STAGE4_TOOLS:
            binary('/usr/bin/' + name, manifest=app_files)
        for path in MAGIC_DATABASES:
            if Path(path).is_file():
                app_files.add(str(install(path).relative_to(tree)))
                break
        else:
            raise RuntimeError('missing host file(1) magic.mgc database')
        # socket.getfqdn() loads the IDNA codec when HTTPServer binds.
        stdlib = Path(sysconfig.get_path('stdlib'))
        for module in (stdlib / 'lib-dynload').glob('unicodedata.*.so'):
            binary(module, module.with_name('unicodedata.so'), manifest=app_files)
        (tree / 'usr/share/git-core/templates').mkdir(parents=True)
        (tree / 'etc/apps.files').write_text('\n'.join(sorted(app_files)) + '\n')
        login_files = set()
        for name in ('login', 'useradd', 'userdel', 'passwd', 'su', 'sudo', 'groups'):
            binary(stage4 / name, 'usr/bin/' + name, manifest=login_files)
        (tree / 'etc/login.files').write_text('\n'.join(sorted(login_files)) + '\n')
        install('stage4/pkg.py', 'usr/lib/pkg.py')
        (tree / 'etc/inittab').write_text((tree / 'etc/inittab').read_text().replace('console::respawn:/bin/sh', 'console::respawn:/usr/bin/login'))
        (tree / 'etc/first-boot').touch()
        (tree / 'etc/passwd').write_text('root:x:0:0:root:/root:/bin/sh\nuser:x:1000:1000:User:/home/user:/bin/sh\n')
        (tree / 'etc/group').write_text('root:x:0:\nsudo:x:27:\nuser:x:1000:\n')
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
    if hyprland:
        from hyprland_runtime import install_hyprland
        install_hyprland(tree, install, binary, hyprland_build, aquamarine_lib,
                        stage4 / 'hyprland-stage4')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--stage4', type=Path)
    parser.add_argument('--hyprland', action='store_true')
    parser.add_argument('--hyprland-build', type=Path)
    parser.add_argument('--aquamarine-lib', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('probe', type=Path)
    parser.add_argument('programs', type=Path, nargs='+')
    args = parser.parse_args()
    if args.hyprland and not args.stage4:
        parser.error('--hyprland requires --stage4')
    if bool(args.hyprland_build) != bool(args.aquamarine_lib) or (args.hyprland_build and not args.hyprland):
        parser.error('--hyprland-build and --aquamarine-lib must be provided together with --hyprland')
    check_output(args.output)
    if args.stage4:
        required = [*dict.fromkeys([*PROGRAMS, *STAGE4_TOOLS, *STAGE4_SHELLS]), 'weston-simple-shm', 'id', 'whoami',
                    'sqlite3', 'curl', 'git']
        missing = [name for name in required if not (Path('/usr/bin') / name).is_file()]
        if missing:
            parser.error('missing Stage4 host programs in /usr/bin: ' + ', '.join(missing))
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        tree = Path(tmp) / 'tree'
        tree.mkdir()
        populate(tree, args.programs, [])
        build(tree, args.probe, args.stage4, args.hyprland, args.hyprland_build, args.aquamarine_lib)
        image = Path(tmp) / 'linux.img'
        with image.open('wb') as file:
            file.truncate((768 if args.hyprland else 192) * MIB)
        run('mkfs.ext2', '-q', '-F', '-b', '1024', '-I', '128', '-m', '0',
            '-O', 'none,filetype,sparse_super,large_file', '-L', 'AKAOS', '-d', tree, image)
        if args.stage4:
            # Apply privileged modes only inside the guest filesystem.
            set_image_owners(image, tree, [
                'sif /home/user uid 1000', 'sif /home/user gid 1000',
                'sif /etc/sudoers mode 0100440',
                *(f'sif /usr/bin/{name} mode 0104755' for name in ('passwd', 'su', 'sudo')),
            ])
        run('e2fsck', '-fn', image)
        os.replace(image, args.output)
