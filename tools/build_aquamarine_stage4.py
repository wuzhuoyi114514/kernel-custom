#!/usr/bin/env python3
"""Build the versioned Aquamarine wl_shm patch against host development libraries."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile


ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / 'stage4/hyprland/aquamarine-0.16.0-shm.patch'


def extract(archive, directory, name):
    with tarfile.open(archive, 'r:*') as source:
        source.extractall(directory, filter='data')
    project = directory / name
    if not (project / 'CMakeLists.txt').is_file():
        raise ValueError(f'{archive} does not contain {name}')
    return project


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True,
                        help='Aquamarine 0.16.0 upstream source archive')
    parser.add_argument('--scanner-source', type=Path, required=True,
                        help='hyprwayland-scanner 0.4.5 upstream source archive')
    parser.add_argument('--build-dir', type=Path, required=True,
                        help='directory that receives prefix/bin and prefix/lib')
    parser.add_argument('--jobs', type=int, default=2)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    build = args.build_dir.resolve()
    build.mkdir(parents=True, exist_ok=True)
    prefix = build / 'prefix'
    env = os.environ.copy()
    env['PATH'] = os.pathsep.join((str(prefix / 'bin'), env.get('PATH', os.defpath)))

    def run(*command, **kwargs):
        subprocess.run(command, check=True, env=env, **kwargs)

    with tempfile.TemporaryDirectory(prefix='sources-', dir=build) as temporary:
        work = Path(temporary)
        scanner = extract(args.scanner_source, work, 'hyprwayland-scanner-0.4.5')
        aquamarine = extract(args.source, work, 'aquamarine-0.16.0')
        run('patch', '--batch', '--forward', '-p1', '-i', PATCH, cwd=aquamarine)

        for source in (PATCH.parent / 'Aka.cpp', PATCH.parent / 'AkaInput.hpp',
                       ROOT / 'include/aka_wm.h'):
            shutil.copyfile(source, aquamarine / 'src/backend' / source.name)

        def cmake(source, target=None):
            output = work / (source.name + '-build')
            run('cmake', '-S', source, '-B', output, '-G', 'Ninja',
                '-DCMAKE_BUILD_TYPE=Release',
                f'-DCMAKE_INSTALL_PREFIX={prefix}',
                '-DCMAKE_INSTALL_LIBDIR=lib',
                f'-DCMAKE_PREFIX_PATH={prefix}')
            targets = ('--target', target) if target else ()
            run('cmake', '--build', output, '--parallel', str(args.jobs), *targets)
            run('cmake', '--install', output)

        cmake(scanner)
        cmake(aquamarine, 'aquamarine')
    print(prefix / 'lib/libaquamarine.so.15')


if __name__ == '__main__':
    main()
