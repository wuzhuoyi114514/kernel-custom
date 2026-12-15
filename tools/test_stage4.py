#!/usr/bin/env python3
"""Boot disposable stage-four roots twice. Only the optional ESP-AT UART is modelled here."""
import argparse
import array
import fcntl
import hashlib
import json
import os
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time

from test_uefi_boot import QMP, REPO
from mk_efi_image import boot_entries, debugfs


def check(condition, details):
    if not condition:
        raise RuntimeError(details)


def modem(conn, errors):
    """Exercise the real COM2 guest driver and parser with fragmented ESP-AT replies."""
    joined = False
    try:
        with conn, conn.makefile('rb') as stream:
            while line := stream.readline():
                line = line.strip()
                reply = b'OK\r\n'
                if line == b'AT+CWJAP="lab","demo-only"':
                    joined = True
                    reply = b'WIFI CONNECTED\r\nWIFI GOT IP\r\n' + reply
                elif line == b'AT+CWJAP?' and joined:
                    reply = b'+CWJAP:"lab","02:01:02:03:04:05",1,-50\r\n' + reply
                elif line == b'AT+CIFSR' and joined:
                    reply = b'+CIFSR:STAIP,"192.0.2.7"\r\n' + reply
                elif line == b'AT+CWQAP':
                    joined = False
                elif line.startswith(b'AT+CIPSEND=') and joined:
                    conn.sendall(b'OK\r\n>')
                    request = stream.read(int(line.split(b'=')[1]))
                    check(request.startswith(b'GET / HTTP/1.0\r\nHost: test.local\r\n'), request)
                    reply = b'SEND OK\r\n+IPD,11:hello radio\r\nCLOSED\r\n'
                elif line not in (b'AT', b'ATE0', b'AT+CWMODE=1', b'AT+CIPMUX=0',
                                  b'AT+CIPSTART="TCP","test.local",80'):
                    reply = b'ERROR\r\n'
                for offset in range(0, len(reply), 8):
                    conn.sendall(reply[offset:offset + 8])
                    time.sleep(.012)
    except Exception as exc:
        errors.append(exc)


def screenshot(qmp, output, name):
    # PPM output avoids third-party host dependencies.
    path = output / (name + '.ppm')
    time.sleep(.6)
    qmp.call('screendump', {'filename': str(path)})
    with path.open('rb') as fp:
        check(fp.readline().strip() == b'P6', path)
        w, h = map(int, fp.readline().split())
        check(fp.readline().strip() == b'255', path)
        data = fp.read()
    check(len(data) == w * h * 3 and w >= 800 and h >= 600, (w, h))
    return w, h, data


def desktop(prompt, qmp, output, gpu):
    check('wltest passed' in prompt('wltest'), 'shared mappings, fork or descriptor passing')
    prompt('desktop', 'desktop ready (virgl)\n' if gpu else 'desktop ready (GOP)\n')
    w, h, image = screenshot(qmp, output, 'desktop')
    for rgb in ('142539', 'fff8e6', 'f2f6fb'):
        check(image.count(bytes.fromhex(rgb)) > 10000, f'missing application color {rgb}')
    qmp.type_command('desk test')
    _, _, saved = screenshot(qmp, output, 'saved')
    check(saved != image, 'notes pixels unchanged')
    # Select Terminal from the dock, irrespective of process startup order.
    def move(dx, dy):
        while dx or dy:
            x, y = max(-70, min(70, dx)), max(-70, min(70, dy))
            qmp.mouse(x, y)
            dx -= x
            dy -= y
            time.sleep(.08)

    def click():
        qmp.mouse(button='left', down=True)
        time.sleep(.15)
        qmp.mouse(button='left', down=False)
        time.sleep(.25)

    move(-116, h // 2 - 38)
    click()
    qmp.type_command('echo hello > terminal.txt')
    time.sleep(.4)
    qmp.type_command('cat terminal.txt')
    _, _, terminal = screenshot(qmp, output, 'terminal')
    check(terminal != saved, 'terminal pixels unchanged')
    # Click in the Files client's content area. First row opens '..'.
    move(116 + 95, -(h // 2 - 38) - 265 + 30 + 38)
    click()
    _, _, files = screenshot(qmp, output, 'files')
    x, y = w // 2 + 40, h // 2 - 265 + 30
    def path_bar(frame):
        return b''.join(frame[3 * (j * w + x):3 * (j * w + x + 300)] for j in range(y, y + 26))
    check(path_bar(files) != path_bar(terminal), 'wl_pointer click did not change directory')
    qmp.send_key('tab')
    time.sleep(.2)
    qmp.send_key('esc')
    check('desktop closed' in prompt(), 'failed desktop exit')
    check('desk test' in prompt('cat notes.txt'), 'wl_keyboard note not persisted')
    check('hello\n' in prompt('cat terminal.txt'), 'terminal command did not execute')
    print('PASS Wayland buffers, keyboard, pointer, dock, terminal and saved note', flush=True)


def boot(build, output, root, device, restart, gpu, upgrade_only=False, single_usb=False):
    usb = device == 'usb0'
    nic = 'e1000' if usb else 'rtl8139'
    esp = f'file={root}' if single_usb else f'snapshot=on,file={build / (device + ".img")}'
    name = ('runusb' if single_usb else device) + ('-restart' if restart else '')
    audio = output / (name + '.wav')
    with tempfile.TemporaryDirectory() as temp, (output / (name + '.log')).open('wb') as log:
        qmp_path = Path(temp) / 'qmp'
        modem_path = Path(temp) / 'modem'
        command = [
            'qemu-system-x86_64', '-machine', 'q35,i8042=off', '-cpu', 'max', '-m', '512',
            '-smp', '2', '-no-reboot', '-monitor', 'none', '-serial', 'stdio',
            '-serial', f'unix:{modem_path},server=on,wait=off',
            '-qmp', f'unix:{qmp_path},server=on,wait=off', '-nic', f'user,model={nic}',
            '-global', 'q35-pcihost.pci-hole64-size=0', '-fw_cfg', 'name=opt/ovmf/X-PciMmio64Mb,string=0',
            '-drive', 'if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd',
            '-drive', 'if=pflash,format=raw,snapshot=on,file=ovmf/OVMF_VARS.4m.fd',
            '-drive', f'if=none,id=esp,format=raw,{esp}',
            '-device', 'qemu-xhci,id=xhci', '-device', 'usb-storage,bus=xhci.0,drive=esp,bootindex=1',
            '-device', 'usb-kbd,bus=xhci.0', '-device', 'usb-mouse,bus=xhci.0',
        ]
        if not single_usb:
            command += ['-drive', f'if=none,id=root,format=raw,file={root}',
                        '-device', 'usb-storage,bus=xhci.0,drive=root' if usb else 'nvme,drive=root,serial=akaos']
        if gpu:
            command += ['-vga', 'none', '-device', 'virtio-vga-gl', '-display', f'egl-headless,rendernode={gpu}']
        else:
            command += ['-display', 'none']
        if not usb and not restart:
            command += ['-audiodev', f'wav,id=sound,path={audio}', '-device', 'AC97,audiodev=sound']
        proc = subprocess.Popen(command, cwd=REPO, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        qmp = None
        errors = []

        def prompt(line=None, suffix='$ ', timeout=100):
            if line is not None:
                proc.stdin.write((line + '\n').encode())
                proc.stdin.flush()
            end = time.monotonic() + timeout
            data = b''
            while not data.replace(b'\r', b'').endswith(suffix.encode()):
                check(time.monotonic() < end, f'{name} timeout waiting for {suffix!r} {data[-400:]!r}')
                if not select.select([proc.stdout], [], [], .3)[0]:
                    continue
                chunk = os.read(proc.stdout.fileno(), 4096)
                check(chunk, f'{name} QEMU stopped {data[-400:]!r}')
                data += chunk
                log.write(chunk)
                log.flush()
                check(not any(token in data for token in (b'PANIC', b'user exception=', b'kernel exception',
                                                         b'Linux signal=', b'wltest failed', b'Traceback')),
                      data[-500:])
            return data.decode(errors='replace').replace('\r', '')[:-len(suffix)]

        def expect(line, expected):
            out = prompt(line)
            check(out.startswith(line + '\n') and expected in out[len(line) + 1:], (line, out))

        def login(user):
            prompt(user, 'Password: ')
            secret = 's4-test-' + user
            check(secret not in prompt(secret), 'password echoed')
            expect('whoami', user + '\n')

        def poweroff():
            proc.stdin.write(b'poweroff\n')
            proc.stdin.flush()
            check(proc.wait(timeout=40) == 0, f'{name} failed to power off')

        try:
            qmp = QMP(qmp_path, proc, time.monotonic() + 40)
            info = prompt(suffix='login: ' if restart else 'New password: ')
            check(('ext2 root USB' if usb else 'ext2 root NVMe') in info, info)
            if gpu:
                check('virgl BLIT readback OK' in info, info)
            if not restart:
                for user in ('root', 'user'):
                    secret = 's4-test-' + user
                    check(secret not in prompt(secret, 'Repeat password: '), 'password echoed')
                    check(secret not in prompt(secret, 'login: ' if user == 'user' else 'New password: '), 'password echoed')
            if single_usb:
                check('AkaOS native x86_64' in info and 'init /sbin/init pid=1' in info, info)
                login('user')
                expect('cat /proc/cmdline', 'init=/sbin/init root=/dev/usb0\n')
                expect('cat /proc/mounts', '/dev/usb0 / ext2 rw')
                expect('initctl status', '/usr/bin/login')
                expect('input', 'PS2Initialized: 0')
                if not restart:
                    qmp.type_command('echo stage4-usb > saved.txt')
                    prompt()
                expect('cat saved.txt', 'stage4-usb\n')
                prompt('exit', 'login: ')
                login('root')
                poweroff()
                print(f'PASS {name} single USB boot, login, USB input, persistence and poweroff', flush=True)
                return
            if restart:
                login('user')
                expect('cat reboot.txt', device + '\n')
                if not usb:
                    expect('cat notes.txt', 'desk test')
                    expect('sample', 'Hello, World!')
                    prompt('exit', 'login: ')
                    login('root')
                    expect('pkg verify', 'sample 2 OK')
                    expect('pkg remove sample', 'removed sample')
                    expect('sample', 'not found')
                prompt('sync')
                print(f'PASS {device} reboot and persistent login', flush=True)
                return
            prompt('user', 'Password: ')
            check('Login incorrect' in prompt('wrong-test', 'login: '), 'bad login accepted')
            login('user')
            expect('id', 'uid=1000(user) gid=1000(user)')
            expect('pwd', '/home/user')
            expect('initctl status', 'AkaOS init PID 1')
            expect('initctl reload', 'request failed')
            expect('poweroff', 'root privileges required')
            expect('cat /proc/cmdline', f'init=/sbin/init root=/dev/{device}\n')
            expect('cat /proc/mounts', '/dev/' + device + ' / ext2 rw')
            expect('input', 'USBKeyboards: 1')
            expect('cat /etc/shadow', 'cannot open')
            expect('echo denied > /etc/passwd', 'cannot open')
            expect('echo denied > /root/private', 'cannot open')
            prompt('echo ' + device + ' > reboot.txt')
            expect('cat reboot.txt', device + '\n')
            if upgrade_only:
                expect('cat /root/upgrade-kept', 'cannot open')
                prompt('exit', 'login: ')
                login('root')
                expect('cat /root/upgrade-kept', 'keep user files')
                expect('initctl status', '/usr/bin/login')
                prompt('exit', 'login: ')
                login('root')
                prompt('sync')
                poweroff()
                print('PASS upgraded root boots PID 1, keeps files, logs in, respawns and powers off', flush=True)
                return
            expect('net', 'Driver: ' + nic + '\nLink: up\nAddress: 10.0.2.')
            expect('net ping 10.0.2.2', 'Reply from 10.0.2.2')
            print(f'PASS {device} + USB HID, {nic} DHCP/ICMP and file permissions', flush=True)
            if not usb:
                expect('stage2 munmap', '64-bit munmap lengths and bounds OK')
                print('PASS native 64-bit munmap lengths and bounds', flush=True)
                prompt('tone 440')
                expect('echo $?', '0\n')
                desktop(prompt, qmp, output, gpu)
                prompt('exit', 'login: ')
                login('root')
                status = prompt('initctl status')
                check('AkaOS init PID 1' in status and '/usr/bin/login' in status, status)
                expect('initctl reload', '')
                expect('whoami', 'root\n')
                port = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                port.connect(str(modem_path))
                worker = threading.Thread(target=modem, args=(port, errors), daemon=True)
                worker.start()
                prompt('wifi join lab', 'Wi-Fi password: ')
                check('wifi: OK' in prompt('demo-only'), 'ESP-AT join failed')
                expect('wifi status', '192.0.2.7')
                expect('wifi get test.local', 'hello radio')
                expect('wifi leave', 'wifi: OK')
                check(not errors, errors)
                print('PASS ESP-AT protocol against a COM2 test peer (no radio)', flush=True)
                for version, op in ((1, 'install'), (2, 'upgrade')):
                    path = '/tmp/pkg' + str(version)
                    prompt(f'pkg build sample {version} /usr/bin/hello {path}')
                    expect('pkg ' + op + ' ' + path, 'installed sample ' + str(version))
                expect('pkg upgrade /tmp/pkg1', 'newer version')
                expect('pkg list', 'sample 2 /opt/bin/sample')
                expect('sample', 'Hello, World!')
                print('PASS local package build, install, upgrade and downgrade rejection', flush=True)
            prompt('sync')
        finally:
            if qmp:
                qmp.close()
            proc.terminate()
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        if not usb:
            # QEMU's WAV backend may leave RIFF lengths at zero on SIGTERM.
            wav = audio.read_bytes()
            check(wav[:4] == b'RIFF' and wav[36:40] == b'data', 'missing PCM')
            check(struct.unpack_from('<HH', wav, 20) == (1, 2), 'expected stereo PCM')
            samples = array.array('h', wav[44:])[::2]
            cycles = sum(prev <= 0 < cur for prev, cur in zip(samples, samples[1:]))
            check(210 <= cycles <= 230 and max(samples) > 1000, f'bad 440 Hz waveform {cycles}')
            print(f'PASS AC97 captured {cycles} cycles in requested half-second tone', flush=True)


def legacy_root(build, disk):
    """Reproduce the pre-init persistent layout and verify a data-preserving upgrade."""
    shutil.copyfile(build / 'seed.img', disk)
    sentinel = disk.parent / 'kept'
    sentinel.write_text('keep user files\n')
    debugfs(disk, [*(f'rm /{path}' for path in
                    ('sbin/init', 'sbin/initctl', 'etc/inittab', 'etc/rcS', 'etc/rc.shutdown',
                     'bin/sh', 'usr/bin/login')),
                   f'write "{sentinel}" /root/upgrade-kept',
                   f'write "{sentinel}" /bin/sh', f'write "{sentinel}" /usr/bin/login'])
    subprocess.run(['e2label', disk, 'ANTIGRAVITY'], check=True)
    def digest(path):
        with path.open('rb') as stream:
            return hashlib.file_digest(stream, 'sha256').digest()
    before = digest(disk)
    protected = ('etc/passwd', 'etc/group', 'etc/profile', 'etc/first-boot', 'root/upgrade-kept')
    def read(path):
        return subprocess.check_output(['debugfs', '-R', f'cat /{path}', disk], stderr=subprocess.DEVNULL)
    contents = {path: read(path) for path in protected}
    command = ['python3', '-B', 'tools/mk_efi_image.py', 'persistent', '--upgrade-init',
               '--rootfs', build / 'seed.img', '--output', disk]
    with disk.open('r+b') as busy:
        fcntl.lockf(busy, fcntl.LOCK_EX | fcntl.LOCK_NB)
        blocked = subprocess.run(command, capture_output=True, cwd=REPO)
        check(blocked.returncode != 0 and b'disk is in use' in blocked.stderr,
              'upgrade modified a locked disk')
    check(digest(disk) == before, 'locked upgrade changed disk')
    subprocess.run(command, check=True, cwd=REPO)
    backup = disk.with_name(disk.name + '.pre-init.bak')
    check(digest(backup) == before, 'upgrade backup differs from original')
    check(contents == {path: read(path) for path in protected}, 'upgrade changed user data or account config')
    check(boot_entries(disk)['sbin/init'] == (0o100755, 0, 0), 'init ownership or permissions')
    check(b'console::respawn:/usr/bin/login' in read('etc/inittab'), 'login is not supervised')
    updated = digest(disk)
    subprocess.run(command, check=True, cwd=REPO)
    check(digest(disk) == updated and not disk.with_name(disk.name + '.pre-init.1.bak').exists(),
          'unchanged upgrade rewrites disk or creates extra backup')
    # Keep local hooks, service definitions and shadow metadata on a later upgrade.
    config = disk.parent / 'local'
    config.write_text('# local config kept\n')
    debugfs(disk, ['rm /etc/rcS', f'write "{config}" /etc/rcS',
                   f'write "{config}" /etc/shadow', 'sif /etc/shadow mode 0100600',
                   'rm /sbin/init'])
    protected = (*protected, 'etc/inittab', 'etc/rcS', 'etc/shadow')
    contents = {path: read(path) for path in protected}
    shadow = boot_entries(disk)['etc/shadow']
    subprocess.run(command, check=True, cwd=REPO)
    check(contents == {path: read(path) for path in protected}, 'upgrade replaced local config or shadow')
    check(boot_entries(disk)['etc/shadow'] == shadow, 'upgrade changed shadow permissions')
    debugfs(disk, ['rm /etc/shadow'])  # Enroll test accounts in the disposable guest.
    subprocess.run(['e2fsck', '-fn', disk], check=True)
    print('PASS legacy root upgrade, original backup, account/config/file preservation and idempotence', flush=True)


def single_usb_image(build, output, directory):
    """Boot the actual runusb layout on a writable copy with no second disk."""
    disk = directory / 'usb.img'
    shutil.copyfile(build / 'akaos-stage4-usb.img', disk)
    seed = build / 'seed.img'
    extracted = directory / 'usb-root.img'
    for restart in (False, True):
        if restart:
            # A physical USB drive is generally larger than the distributed image.
            with disk.open('r+b') as image:
                image.truncate(512 * 1024 * 1024)
            subprocess.run(['sgdisk', '--move-second-header', disk], check=True)
        table = json.loads(subprocess.check_output(['sfdisk', '--json', disk]))['partitiontable']
        esp, root = table['partitions']
        check(table['label'] == 'gpt' and table['sectorsize'] == 512 and esp['name'] == 'AkaOSESP'
              and root['name'] == 'AkaOSRoot' and root['size'] * 512 == seed.stat().st_size, table)
        start = root['start'] * 512
        end = start + root['size'] * 512

        def outside_root():
            with disk.open('rb') as image:
                digest = hashlib.sha256(image.read(start))
                image.seek(end)
                for block in iter(lambda: image.read(1024 * 1024), b''):
                    digest.update(block)
            return digest.digest()

        before = outside_root()
        boot(build, output, disk, 'usb0', restart, None, single_usb=True)
        check(outside_root() == before, 'USB write escaped the ext2 partition')
        subprocess.run(['sgdisk', '--verify', disk], check=True)
        with disk.open('rb') as image, extracted.open('wb') as fs:
            image.seek(start)
            while image.tell() < end:
                data = image.read(min(1024 * 1024, end - image.tell()))
                check(data, 'truncated USB root partition')
                fs.write(data)
        subprocess.run(['e2fsck', '-fn', extracted], check=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--gpu', type=Path, help='require VirGL via the specified DRM render node')
    modes.add_argument('--upgrade-only', action='store_true', help='exercise persistent init migration and boot')
    modes.add_argument('--usb-image-only', action='store_true', help='boot the standalone runusb image twice')
    args = parser.parse_args()
    build = args.build.resolve()
    output = build / ('test-gl' if args.gpu else 'test')
    output.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        disk = Path(tmp) / 'root.img'
        if args.upgrade_only:
            legacy_root(build, disk)
            boot(build, output, disk, 'nvme0n1', False, None, upgrade_only=True)
            subprocess.run(['e2fsck', '-fn', disk], check=True)
            return
        if not args.gpu:
            single_usb_image(build, output, Path(tmp))
            if args.usb_image_only:
                return
        for device in ('nvme0n1', 'usb0'):
            if device == 'nvme0n1':
                legacy_root(build, disk)
            else:
                shutil.copyfile(build / 'seed.img', disk)
            for restart in (False, True):
                boot(build, output, disk, device, restart, args.gpu if not restart and device != 'usb0' else None)
                subprocess.run(['e2fsck', '-fn', disk], check=True)


if __name__ == '__main__':
    main()
