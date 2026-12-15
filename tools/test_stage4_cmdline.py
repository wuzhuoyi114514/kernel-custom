#!/usr/bin/env python3
"""Check the actual Stage4 EFI partitions across incremental make invocations."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from mk_efi_image import ESP_OFFSET
from test_uefi_boot import REPO


def main(build):
    with tempfile.TemporaryDirectory(dir=build, prefix='cmdline-') as tmp:
        work = Path(tmp)
        local = work / 'cmdline.txt'
        seed = work / 'seed.img'
        seed.symlink_to(build.resolve() / 'seed.img')
        nvme, usb, standalone = (work / name for name in
                                 ('nvme0n1.img', 'usb0.img', 'akaos-stage4-usb.img'))
        env = os.environ.copy()
        for key in ('CMDLINE', 'EFI_CMDLINE', 'MAKEFLAGS', 'MAKEOVERRIDES', 'MFLAGS', 'init'):
            env.pop(key, None)

        def make(*args, fail=False):
            # Use the existing seed read-only and keep all boot images local to this test.
            result = subprocess.run(['make', '-s', '-j3', '-o', seed, f'S4={work}',
                                     f'CMDLINE_FILE={local}', *args], cwd=REPO, env=env,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if fail:
                if not result.returncode or '2047 ASCII bytes' not in result.stdout:
                    raise RuntimeError('expected EFI length rejection\n' + result.stdout)
            elif result.returncode:
                raise RuntimeError(result.stdout)

        def check(image, expected):
            line = subprocess.check_output(['mtype', '-i', f'{image}@@{ESP_OFFSET}', '::cmdline.txt'])
            if line != (expected + '\n').encode('ascii'):
                raise RuntimeError(f'{image.name}: expected {expected!r}, got {line!r}')

        local.write_text('boot_silent\n')
        custom = "quiet init=/bin/sh label=it's-mine otherroot=1"
        make('stage4-image', 'CMDLINE=' + custom)
        check(nvme, custom + ' root=/dev/nvme0n1')
        for image in (usb, standalone):
            check(image, custom + ' root=/dev/usb0')
        before = [image.stat().st_mtime_ns for image in (nvme, usb, standalone)]
        make('stage4-image', 'CMDLINE=' + custom)
        if before != [image.stat().st_mtime_ns for image in (nvme, usb, standalone)]:
            raise RuntimeError('unchanged kernel arguments rebuilt a boot image')

        make(nvme)
        check(nvme, 'boot_silent root=/dev/nvme0n1')
        local.write_text('root=/dev/sdb init=/sbin/init\n')
        make(nvme, usb, 'stage4-usb-image')
        for image in (nvme, usb, standalone):
            check(image, 'root=/dev/sdb init=/sbin/init')
        make(nvme, 'init=/bin/sh')
        check(nvme, 'init=/bin/sh root=/dev/nvme0n1')
        local.unlink()
        make(nvme)
        check(nvme, 'init=/sbin/init root=/dev/nvme0n1')
        make(nvme, 'CMDLINE=' + 'x' * 2047, fail=True)  # The default root also takes space.
        check(nvme, 'init=/sbin/init root=/dev/nvme0n1')
        print('PASS Stage4 EFI arguments, precedence, defaults, incremental builds and length limit')


if __name__ == '__main__':
    main(Path(sys.argv[1]))
