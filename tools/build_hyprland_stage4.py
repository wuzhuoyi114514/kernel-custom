#!/usr/bin/env python3
"""Build the Stage4 Hyprland patch from local, versioned Git checkouts."""
import argparse
import os
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / 'stage4/hyprland/hyprland-0.57.2-shm.patch'
REVISIONS = {
    'source': '11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947',
    'udis86': '5336633af70f3917760a6d441ff02d93477b0c86',
    'glaze': 'b518eec7a22e56ffa238b072c07f47efa7cea97f',
    'protocols': '044a434ec371f985655389bcef09286b1af3d77c',
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('source', 'glaze', 'protocols', 'prefix', 'build-dir'):
        parser.add_argument('--' + name, required=True, type=Path)
    parser.add_argument('--jobs', default=2, type=int)
    parser.add_argument('--configure-only', action='store_true')
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    src, glaze, protocols, prefix, build = (
        getattr(args, name).resolve()
        for name in ('source', 'glaze', 'protocols', 'prefix', 'build_dir')
    )
    for name, path in zip(REVISIONS, (src, src / 'subprojects/udis86', glaze, protocols)):
        revision = subprocess.check_output(['git', '-C', path, 'rev-parse', 'HEAD'], text=True).strip()
        if revision != REVISIONS[name]:
            parser.error(f'{path} is at {revision}, expected {REVISIONS[name]}')
    for path in ('bin/hyprwayland-scanner', 'lib/libaquamarine.so.15'):
        if not (prefix / path).is_file():
            parser.error(f'{prefix / path} is missing. Build Aquamarine first.')

    git_apply = ['git', '-C', src, 'apply']
    if subprocess.run([*git_apply, '--reverse', '--check', PATCH], capture_output=True).returncode:
        subprocess.run([*git_apply, '--check', PATCH], check=True)
        subprocess.run([*git_apply, PATCH], check=True)

    env = os.environ.copy()
    env['PATH'] = os.pathsep.join((str(prefix / 'bin'), env.get('PATH', os.defpath)))
    env['PKG_CONFIG_PATH'] = os.pathsep.join(filter(None, (str(prefix / 'lib/pkgconfig'),
        str(prefix / 'share/pkgconfig'), env.get('PKG_CONFIG_PATH'))))

    def run(*command):
        subprocess.run(command, env=env, check=True)

    protocol_build = build.parent / (build.name + '-protocols')
    run('cmake', '-S', protocols, '-B', protocol_build, '-G', 'Ninja',
        f'-DCMAKE_INSTALL_PREFIX={prefix}')
    run('cmake', '--install', protocol_build)
    run('cmake', '-S', src, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
        f'-DCMAKE_PREFIX_PATH={prefix}', '-DUSE_TRACY=OFF',
        '-DCMAKE_DISABLE_FIND_PACKAGE_glaze=TRUE', '-DFETCHCONTENT_FULLY_DISCONNECTED=ON',
        f'-DFETCHCONTENT_SOURCE_DIR_GLAZE={glaze}')
    if not args.configure_only:
        run('cmake', '--build', build, '--parallel', str(args.jobs), '--target', 'Hyprland')
        print(build / 'Hyprland')


if __name__ == '__main__':
    main()
