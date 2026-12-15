#!/usr/bin/env python3
"""Boot the native kernel and exercise ring-3 memory, SMP and shell paths."""
import argparse
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import tempfile
import time

from test_uefi_boot import QMP, REPO


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(image, ram, cpus, output, disk=None, restart=False):
    output.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as tmp, (output / 'serial.log').open('wb') as log:
        qmp_path = Path(tmp) / 'qmp'
        command = [
            'qemu-system-x86_64', '-machine', 'q35,i8042=off' if disk else 'q35', '-accel', 'tcg,thread=multi',
            '-m', str(ram), '-smp', str(cpus), '-display', 'none', '-no-reboot',
            '-drive', 'if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd',
            '-drive', 'if=pflash,format=raw,snapshot=on,file=ovmf/OVMF_VARS.4m.fd',
            '-qmp', f'unix:{qmp_path},server=on,wait=off', '-monitor', 'none', '-serial', 'stdio',
        ]
        if disk:
            command += [
                '-global', 'q35-pcihost.pci-hole64-size=0',
                '-fw_cfg', 'name=opt/ovmf/X-PciMmio64Mb,string=0',
                '-drive', f'if=ide,index=0,format=raw,file={disk}',
                '-drive', f'if=none,id=usbboot,format=raw,snapshot=on,file={image}',
                '-device', 'qemu-xhci,id=xhci',
                '-device', 'usb-storage,bus=xhci.0,drive=usbboot,bootindex=1',
                '-device', 'usb-kbd,bus=xhci.0', '-device', 'usb-mouse,bus=xhci.0',
            ]
        else:
            command += ['-drive', f'if=ide,index=0,format=raw,snapshot=on,file={image}']
        process = subprocess.Popen(command, cwd=REPO, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        qmp = None

        def prompt(line=None, timeout=40):
            if line is not None:
                process.stdin.write((line + '\n').encode())
                process.stdin.flush()
            end = time.monotonic() + timeout
            data = b''
            while not data.endswith(b'$ '):
                check(time.monotonic() < end, f'timeout after {line!r}: {data[-500:]!r}')
                if not select.select([process.stdout], [], [], 0.5)[0]:
                    continue
                chunk = os.read(process.stdout.fileno(), 4096)
                check(chunk, f'QEMU exited after {line!r}: {data[-500:]!r}')
                log.write(chunk)
                log.flush()
                data += chunk
                for fail in (b'PANIC', b'kernel exception', b'stage2 FAIL'):
                    check(fail not in data, f'guest failure after {line!r}: {data[-500:]!r}')
            if line != 'stage2 faults':
                check(b'user exception=' not in data, f'unexpected user fault: {data[-500:]!r}')
            return data.decode(errors='replace').replace('\r', '')

        try:
            qmp = QMP(qmp_path, process, time.monotonic() + 90)
            boot = prompt(timeout=90)
            for marker in ('heap grow and release OK', f'SMP online={cpus} ', 'init /sbin/init pid=1'):
                check(marker in boot, f'missing {marker!r} in {boot!r}')
            pm = re.search(r'PMM managed=(\d+) KiB first=([0-9a-f]+)', boot)
            check(pm and int(pm[1]) > 128 * 1024, 'page pool does not exceed 128 MiB')
            if ram > 4096:
                check(int(pm[1]) > 4096 * 1024 and int(pm[2], 16) >= 1 << 32, 'high RAM missing')
            qmp.type_command('uname -a')
            check('AkaOS 0.1 x86_64\n' in prompt(), 'keyboard or ELF64 exec failed')
            check('\n/root\n' in prompt('pwd'), 'init cwd')
            if disk:
                check('ext2 root SATA' in boot, boot)
                check('USBKeyboards: 1' in prompt('input'), 'no native USB keyboard')
                if restart:
                    check('\nnative64\n' in prompt('cat /tmp/n/c'), 'SATA contents lost across restart')
                    print('PASS x86_64 USB keyboard and SATA persistence after restart', flush=True)
                    return
            for line in ('mkdir /tmp/n', 'echo native64 > /tmp/n/a', 'cp /tmp/n/a /tmp/n/b',
                         'mv /tmp/n/b /tmp/n/c', 'rm /tmp/n/a'):
                check(prompt(line) == line + '\n$ ', f'failed: {line}')
            check('\nnative64\n' in prompt('cat /tmp/n/c | grep native'), 'ext2 or pipeline')
            check('\n/tmp/n/c\n' in prompt('find /tmp/n'), 'directory iteration')
            if disk:
                check(prompt('sync') == 'sync\n$ ', 'flush failed')
                return
            check('PID TID PPID STATE TICKS NAME' in prompt('ps'), 'process list')
            result = prompt('stage2 large' if ram > 4096 else 'stage2', timeout=120)
            for marker in ('stage2 PASS', 'partial unmap, shared TLB and brk reclaim OK', 'COW copyout, parent isolation and reclaim OK',
                           'pipe blocking and process reap OK', f'cpumask={(1 << cpus) - 1:x} '):
                check(marker in result, result)
            if ram > 4096:
                check('mapped=144 MiB pages=36864' in result, result)
            faults = prompt('stage2 faults')
            check(faults.count('user exception=14 ') == 3 and
                  'read-only, unmapped and NX faults isolated OK' in faults, faults)
            report = prompt('cat /proc/cpuinfo')
            for cpu in range(cpus):
                check(re.search(rf'cpu {cpu} apic \d+ ticks [1-9]\d* switches [1-9]\d*', report), report)
            check('Hello, World!' in prompt('hello'), 'shell failed to resume')
            qmp.call('screendump', {'filename': str(output / 'shell.ppm')})
            print(f'PASS x86_64 {ram} MiB {cpus} CPU, managed {pm[1]} KiB, first 0x{pm[2]}', flush=True)
        finally:
            if qmp:
                qmp.close()
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--image', type=Path, required=True)
    parser.add_argument('--persistent', type=Path)
    parser.add_argument('--seed', type=Path)
    args = parser.parse_args()
    for memory, ncpu in ((256, 1), (256, 2), (4608, 4)):
        run(args.image.resolve(), memory, ncpu, REPO / f'build/x86_64/tests/{memory}m-{ncpu}cpu')
    if args.persistent and args.seed:
        root = REPO / 'build/x86_64/tests'
        with tempfile.TemporaryDirectory(dir=root) as tmp:
            disk = Path(tmp) / 'test-root.img'
            shutil.copyfile(args.seed, disk)
            for restart in (False, True):
                run(args.persistent.resolve(), 4608, 4, root / ('restart' if restart else 'usb'), disk, restart)
            subprocess.run(['e2fsck', '-fn', disk], check=True)
