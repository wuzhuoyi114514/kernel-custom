#!/usr/bin/env python3
"""Boot the regular stage4 kernel with a missing init on a disposable root."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

from mk_efi_image import debugfs
from test_stage4 import check, screenshot
from test_uefi_boot import QMP, REPO, wait_for


def main():
    stage4 = REPO / 'build/stage4'
    output = REPO / 'build/panic-test'
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        disk = Path(tmp) / 'root.img'
        shutil.copyfile(stage4 / 'seed.img', disk)
        debugfs(disk, ['rm /sbin/init'])
        sock = Path(tmp) / 'qmp'
        serial = output / 'panic.log'
        serial.unlink(missing_ok=True)
        proc = subprocess.Popen([
            'qemu-system-x86_64', '-machine', 'q35,i8042=off', '-cpu', 'max', '-m', '512',
            '-smp', '2', '-no-reboot', '-monitor', 'none', '-display', 'none', '-nic', 'none',
            '-serial', f'file:{serial}', '-qmp', f'unix:{sock},server=on,wait=off',
            '-global', 'q35-pcihost.pci-hole64-size=0', '-fw_cfg', 'name=opt/ovmf/X-PciMmio64Mb,string=0',
            '-drive', 'if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd',
            '-drive', 'if=pflash,format=raw,snapshot=on,file=ovmf/OVMF_VARS.4m.fd',
            '-drive', f'if=none,id=esp,format=raw,snapshot=on,file={stage4 / "nvme0n1.img"}',
            '-device', 'qemu-xhci,id=xhci', '-device', 'usb-storage,bus=xhci.0,drive=esp,bootindex=1',
            '-drive', f'if=none,id=root,format=raw,file={disk}', '-device', 'nvme,drive=root,serial=akaos',
        ], cwd=REPO)
        qmp = None
        try:
            qmp = QMP(sock, proc, time.monotonic() + 60)
            log = wait_for(proc, serial, lambda s: 'System halted' in s, 60, 'init panic')
            for marker in ('init /sbin/init failed errno=2', 'PANIC cannot load init',
                           'Init path=/sbin/init', 'Root=/dev/nvme0n1', 'Errno=2 (ENOENT)'):
                check(marker in log, log[-500:])
            w, h, image = screenshot(qmp, output, 'panic')
            for color in ('0c1421', '172438', 'ff926e', 'f2f6fc', 'a4b8ce'):
                check(image.count(bytes.fromhex(color)) > 500, f'missing panic color {color}')
            print(f'PASS stage4 missing init, serial diagnostics and panic screen ({w}x{h})')
        finally:
            if qmp:
                qmp.close()
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()


if __name__ == '__main__':
    main()
